# Диагностика аварийного завершения клиента 1С в GitHub Actions.
#
# Зачем: клиент падает с 0xC0000005 (access violation в нативном коде), Попытка
# в 1С такой сбой не ловит, процесс умирает мгновенно, и в логе остаётся только
# «код возврата -1073741819». По шагам теста виновника не найти: ВыполнитьТесты
# обходит Соответствие в хеш-порядке, поэтому «последний тест в отчёте» ничего
# не значит.
#
# Что даёт этот скрипт:
#   enable  — включает LocalDumps Windows Error Reporting для клиента 1С
#             (ветка HKCU, администратор не нужен): при падении WER сам
#             положит .dmp в указанный каталог;
#   report  — после падения печатает в лог шага и в сводку прогона faulting
#             module и fault offset из журнала Application, список дампов и
#             содержимое отчёта WER;
#   disable — снимает настройку (раннеры одноразовые, но чистить за собой
#             дешевле, чем объяснять, откуда на машине разработчика взялись
#             дампы).
#
# Разбор дампа: нужен dll + pdb того же прогона (артефакты AddIn.zip и
# windows-bin<arch>), см. Docs/BuildLibrary.md, раздел «Разбор падения клиента».
#
# Примеры:
#   pwsh scripts/ci-crash-report.ps1 -Action enable  -DumpFolder "$PWD\dumps"
#   pwsh scripts/ci-crash-report.ps1 -Action report  -DumpFolder "$PWD\dumps" -Since $start
#   pwsh scripts/ci-crash-report.ps1 -Action disable

param(
	[Parameter(Mandatory = $true)]
	[ValidateSet('enable', 'report', 'disable')]
	[string]$Action,

	[string]$DumpFolder = (Join-Path (Get-Location).Path 'dumps'),

	# Момент запуска клиента: журнал фильтруется по нему, иначе в отчёт попадут
	# падения предыдущих шагов и предыдущих прогонов на том же раннере.
	[datetime]$Since = (Get-Date).AddMinutes(-30),

	# WER пишет дамп асинхронно, уже после смерти процесса: ждать обязательно.
	[int]$TimeoutSec = 60,

	# Имена процессов, для которых включаются дампы: 1cv8ct — тонкий клиент
	# (его запускает автотест), 1cv8t/1cv8 — на случай, если сценарий поменяют.
	[string[]]$ProcessNames = @('1cv8ct.exe', '1cv8t.exe', '1cv8.exe')
)

$ErrorActionPreference = 'Stop'

# Кодировка вывода. Без этого Write-Host с кириллицей при прогоне из Windows
# PowerShell 5.1 (кодовая страница консоли 866/1251) превращается в «???» —
# отчёт читать невозможно. В Actions вывод и так UTF-8, но лишним не будет;
# try/catch — потому что в перенаправленном хосте настройка может не взлететь.
try {
	$utf8 = New-Object System.Text.UTF8Encoding $false
	[Console]::OutputEncoding = $utf8
	$OutputEncoding = $utf8
}
catch {
	# Настройка не критична: отчёт уйдёт в файл/аннотацию, а не только в консоль.
}

$werRoot = 'HKCU:\Software\Microsoft\Windows\Windows Error Reporting\LocalDumps'

function Write-Summary([string] $text) {
	if ($env:GITHUB_STEP_SUMMARY) {
		Add-Content -Path $env:GITHUB_STEP_SUMMARY -Value $text -Encoding utf8
	}
}

function Write-Annotation([string] $text, [string] $level = 'notice') {
	# Аннотации check-run видны публично, логи шага — только владельцу
	# репозитория; при разборе падений снаружи это единственный канал.
	$oneLine = ($text -replace '%', '%25' -replace "`r", '' -replace "`n", '%0A')
	Write-Host "::$level::$oneLine"
}

switch ($Action) {

	'enable' {
		New-Item -ItemType Directory -Force -Path $DumpFolder | Out-Null
		foreach ($name in $ProcessNames) {
			$key = Join-Path $werRoot $name
			New-Item -Path $key -Force | Out-Null
			# DumpType 1 = мини-дамп: список модулей и стеки потоков. Этого
			# хватает, чтобы по PDB получить имена функций и номера строк.
			# 2 (полный дамп со всей памятью) для стека не нужен и весит
			# сотни мегабайт — включать вручную, если понадобятся данные кучи.
			New-ItemProperty -Path $key -Name 'DumpFolder' -PropertyType ExpandString `
				-Value $DumpFolder -Force | Out-Null
			New-ItemProperty -Path $key -Name 'DumpType' -PropertyType DWord `
				-Value 1 -Force | Out-Null
			New-ItemProperty -Path $key -Name 'DumpCount' -PropertyType DWord `
				-Value 5 -Force | Out-Null
			Write-Host "LocalDumps: $name -> $DumpFolder (mini)"
		}
	}

	'report' {
		# 1. Дампы: ждём, потому что WER пишет их своим процессом уже после
		#    того, как упавший процесс завершился.
		$deadline = (Get-Date).AddSeconds($TimeoutSec)
		$dumps = @()
		do {
			$dumps = @(Get-ChildItem -Path $DumpFolder -Filter '*.dmp' -File -ErrorAction SilentlyContinue)
			if ($dumps.Count -gt 0) { break }
			Start-Sleep -Seconds 2
		} while ((Get-Date) -lt $deadline)

		Write-Host '--- дампы ---'
		if ($dumps.Count -eq 0) {
			Write-Host "нет .dmp в $DumpFolder (WER не сохранил: LocalDumps не включён,"
			Write-Host ' другой пользователь сеанса или сбой не был нарушением доступа)'
		}
		foreach ($dump in $dumps) {
			Write-Host ("   {0} ({1:N1} МБ)" -f $dump.FullName, ($dump.Length / 1MB))
		}

		# 2. Журнал Application: ID 1000 — «Application Error» с faulting module,
		#    ID 1001 — «Windows Error Reporting» с подписью и путём отчёта.
		#    Именно faulting module отвечает на вопрос «что чинить».
		Write-Host '--- журнал Application (Application Error / WER) ---'
		$events = @()
		try {
			# Отбор по имени процесса, а не по провайдеру: ID 1001 в Application
			# пишет не только WER, но и BugCheck (синий экран), а его
			# отображаемое имя провайдера — тоже «Windows Error Reporting»,
			# так что по нему посторонний сбой раннера не отсечь. Имя процесса
			# есть в тексте любого нужного нам события и не зависит от языка
			# системы.
			$events = @(Get-WinEvent -FilterHashtable @{
				LogName   = 'Application'
				Id        = 1000, 1001
				StartTime = $Since
			} -ErrorAction Stop |
				Where-Object {
					$message = $_.Message
					@($ProcessNames | Where-Object { $message -like "*$_*" }).Count -gt 0
				})
		}
		catch {
			Write-Host "журнал недоступен: $($_.Exception.Message)"
		}
		if ($events.Count -eq 0) {
			Write-Host 'событий нет (сбой мог быть в шаге до запуска клиента)'
		}
		# Поля события ищем в двух локалях: раннеры Actions англоязычные, но
		# локальный прогон идёт на русской Windows, и без второго варианта отчёт
		# молча остаётся без faulting module — то есть без ответа «что чинить».
		$faultRegex = '^(Faulting module name|Имя сбойного модуля|Exception code|Код исключения|Fault offset|Смещение ошибки|Смещение сбойного модуля|Faulting application name|Имя сбойного приложения)'
		$moduleRegex = '^(Faulting module name|Имя сбойного модуля)'

		$faultLines = @()
		foreach ($event in ($events | Sort-Object TimeCreated)) {
			Write-Host ("   [{0:HH:mm:ss}] id={1} {2}" -f $event.TimeCreated, $event.Id, $event.ProviderName)
			Write-Host $event.Message
			# Строки про модуль вытаскиваем отдельно: они уходят в аннотацию,
			# где важен короткий текст, а не весь Message.
			$faultLines += ($event.Message -split "`r?`n" |
				ForEach-Object { $_.Trim() } |
				Where-Object { $_ -match $faultRegex })
		}

		# 3. Отчёт WER рядом с дампом: там же сигнатура отказавшего модуля.
		$werReports = @(Get-ChildItem -Path $DumpFolder -Filter '*.wer' -File -ErrorAction SilentlyContinue)
		foreach ($report in $werReports) {
			Write-Host "--- $($report.Name) ---"
			Get-Content $report.FullName -ErrorAction SilentlyContinue |
				Where-Object { $_ -match '^(Sig\[|DynamicSig\[|AppName|AppPath|EventType|Response)' }
		}

		# 4. Сводка: одна строка, по которой видно, куда смотреть.
		$module = ($faultLines | Where-Object { $_ -match $moduleRegex } |
			Select-Object -First 1)
		$verdict = if ($module) { $module } else { 'faulting module не определён (см. журнал шага)' }
		Write-Summary "`n**Аварийное завершение клиента:** $verdict`n"
		if ($dumps.Count -gt 0) {
			Write-Summary ("`nДампы: " + (($dumps | ForEach-Object { "``$($_.Name)``" }) -join ', ') +
				". Символы: артефакт ``windows-bin<arch>`` этого прогона.`n")
		}
		Write-Annotation ("windows-crash: " + $verdict + $(if ($dumps.Count -gt 0) {
			"; дампов " + $dumps.Count } else { '; дампа нет' })) 'warning'

		if ($env:GITHUB_OUTPUT) {
			$dumpPath = if ($dumps.Count -gt 0) { $dumps[0].FullName } else { '' }
			"dump=$dumpPath" | Out-File -FilePath $env:GITHUB_OUTPUT -Append -Encoding utf8
			"faultingModule=$module" | Out-File -FilePath $env:GITHUB_OUTPUT -Append -Encoding utf8
		}
	}

	'disable' {
		foreach ($name in $ProcessNames) {
			$key = Join-Path $werRoot $name
			if (Test-Path $key) {
				Remove-Item -Path $key -Recurse -Force
				Write-Host "LocalDumps снят: $name"
			}
		}
	}
}
