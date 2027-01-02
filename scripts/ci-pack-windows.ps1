# Упаковка артефактов VanessaExt в GitHub Actions.
#
# Повторяет прежний ручной сценарий упаковки, но без обращения к внешнему API:
# Linux-библиотеки приходят не через api/buildjobs, а как артефакт job'а linux
# (actions/download-artifact кладёт AddIn.zip в каталог linux-addin).
#
# Что делает:
#   1. забирает собранные Win32/Win64 dll из bin32/bin64;
#   2. распаковывает Linux-артефакт и переименовывает все четыре библиотеки
#      (плюс .debug) с постфиксом версии — так их ждёт manifest.xml;
#   3. собирает AddIn.zip (4 библиотеки + manifest.xml) и Debug.zip (символы:
#      .so.debug с Linux и pdb с Windows);
#   4. укладывает AddIn.zip в макет внешней обработки Example/Templates/VanessaExt,
#      а keywords.json — в макет Keywords, чтобы .epf собирался с компонентой внутри.
#
# Запуск (из корня репозитория, после manifest.ps1 и сборки):
#   powershell -File scripts/ci-pack-windows.ps1 -version 1.3.9.42

param(
	[string]$project = 'VanessaExt',
	[string]$version = $env:BUILD_VERSION,
	[string]$path = (Get-Location).Path,
	[string]$linuxArtifactDir = 'linux-addin'
)

$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrWhiteSpace($version)) {
	throw 'Не задана версия: передайте -version или переменную окружения BUILD_VERSION'
}

$postfix = '_' + ($version -replace '\.', '-')

function Assert-File($filePath, $what) {
	if (-not (Test-Path $filePath)) {
		throw "Не найден $what : $filePath"
	}
}

# Проверка готового архива: у каждой записи, кроме manifest.xml, имя должно
# нести постфикс версии (VanessaExtWin64_1-4-0-22-g4f5211c.dll). Это не
# косметика: платформа кэширует подключённую библиотеку по имени файла, и
# библиотека без версии в имени (VanessaExtWin64.dll) при переходе между
# сборками в одном сеансе/каталоге даёт коллизию — подгружается уже загруженная
# старая копия, хотя манифест указывает на новую. Кроме того, имя без постфикса
# не совпадёт с путём из manifest.xml, и компонента просто не подключится.
# Поэтому проверяем не список на диске (его мы и так формируем сами), а именно
# содержимое архива: имя записи в zip — это ровно то, что увидит платформа.
function Assert-VersionedZipEntries($zipPath) {
	Add-Type -AssemblyName System.IO.Compression.FileSystem
	$bad = @()
	$archive = [System.IO.Compression.ZipFile]::OpenRead($zipPath)
	try {
		foreach ($entry in $archive.Entries) {
			if ($entry.FullName -eq 'manifest.xml') { continue }
			if ($entry.FullName -notlike "*${postfix}*") { $bad += $entry.FullName }
		}
	}
	finally {
		$archive.Dispose()
	}
	if ($bad.Count -gt 0) {
		throw ("в $([System.IO.Path]::GetFileName($zipPath)) есть записи без постфикса версии " +
			"${postfix}: $($bad -join ', ')")
	}
}

# Сборка zip без зависимости от времени файлов: порядок записей — по имени,
# отметка времени у всех записей одна. Compress-Archive кладёт в архив реальный
# mtime каждого файла, поэтому один и тот же набор файлов давал разные байты от
# сборки к сборке. Это ломает не эстетику, а контракт с потребителем: номер
# версии у нас привязан к коммиту (scripts/ci-version.sh), перезапуск того же
# коммита даёт тот же тег, action-gh-release заменяет в нём AddIn.zip — и хеш
# SHA256, который хранит vanessa-automation (lib/packages.os, lib/packages.json),
# перестаёт совпадать с файлом, хотя версия та же. С фиксированными mtime
# пересборка того же коммита даёт побайтно тот же AddIn.zip, и хеш остаётся
# верным.
function New-ReproducibleZip($entries, $destination) {
	Add-Type -AssemblyName System.IO.Compression
	Add-Type -AssemblyName System.IO.Compression.FileSystem

	if (Test-Path $destination) { Remove-Item $destination -Force }
	$stamp = New-Object System.DateTimeOffset(1980, 1, 1, 0, 0, 0, [System.TimeSpan]::Zero)
	$stream = [System.IO.File]::Create($destination)
	try {
		$zip = New-Object System.IO.Compression.ZipArchive(
			$stream, [System.IO.Compression.ZipArchiveMode]::Create, $false)
		try {
			foreach ($file in ($entries | Sort-Object { [System.IO.Path]::GetFileName($_) })) {
				$entry = $zip.CreateEntry(
					[System.IO.Path]::GetFileName($file),
					[System.IO.Compression.CompressionLevel]::Optimal)
				$entry.LastWriteTime = $stamp
				$target = $entry.Open()
				try {
					$bytes = [System.IO.File]::ReadAllBytes($file)
					$target.Write($bytes, 0, $bytes.Length)
				}
				finally { $target.Dispose() }
			}
		}
		finally { $zip.Dispose() }
	}
	finally { $stream.Dispose() }
}

# 1. Windows-библиотеки лежат в подкаталогах Release, а упаковщик ждёт их в корне.
#    Символы (.pdb) остаются на месте — их забирает шаг сборки Debug.zip ниже.
foreach ($arch in @('32', '64')) {
	$source = Join-Path $path "bin$arch\Release\${project}Win$arch.dll"
	Assert-File $source "собранный ${project}Win$arch.dll"
	Copy-Item -Path $source -Destination $path -Force
}

# 2. Linux-артефакт. download-artifact с одним файлом кладёт его прямо в
#    linux-addin\AddIn.zip, но структуру не гарантируем — ищем рекурсивно.
#    Распаковываем в отдельный каталог и забираем оттуда ТОЛЬКО библиотеки:
#    при распаковке в корень manifest.xml из Linux-архива затирает тот, что
#    написал manifest.ps1, и в AddIn.zip уезжает манифест из Linux-джобы.
#    Пока обе джобы считают версию одинаково, разницы не видно, но правка
#    manifest.ps1 тогда молча не доезжает до Windows-артефакта.
$linuxZip = Get-ChildItem -Path (Join-Path $path $linuxArtifactDir) -Filter 'AddIn.zip' -Recurse -ErrorAction SilentlyContinue |
	Select-Object -First 1
if (-not $linuxZip) {
	throw "Не найден Linux-артефакт AddIn.zip в каталоге $linuxArtifactDir"
}
Write-Host "Linux-артефакт: $($linuxZip.FullName)"

$linuxDir = Join-Path $path '.linux-addin'
if (Test-Path $linuxDir) { Remove-Item $linuxDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $linuxDir | Out-Null
# ZipFile, а не Expand-Archive: под Windows PowerShell 5.1 (а скрипт запускают
# и локально через powershell.exe) Expand-Archive с -Force падает на перегрузке
# ExtractToDirectory с тремя аргументами — она есть только в pwsh 7.
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::ExtractToDirectory($linuxZip.FullName, $linuxDir)

$linuxLibs = @(Get-ChildItem -Path $linuxDir -Filter '*.so*' -File -Recurse)
if ($linuxLibs.Count -eq 0) {
	throw "В Linux-артефакте нет библиотек *.so : $($linuxZip.FullName)"
}
foreach ($lib in $linuxLibs) {
	Copy-Item -Path $lib.FullName -Destination (Join-Path $path $lib.Name) -Force
	Write-Host "Linux-библиотека: $($lib.Name)"
}

$debugFiles = @(
	"${project}Lin32${postfix}.so.debug",
	"${project}Lin64${postfix}.so.debug"
)

# Windows-символы: pdb и индекс symbols-win<arch>.txt из артефактов
# windows-bin-<arch> (шаг сборки кладёт их рядом с dll в bin<arch>\Release).
# Имя pdb НЕ версионируется: отладчик ищет файл по имени из CodeView-записи
# dll, и переименованный VanessaExtWin64_1-4-0-21.pdb он не найдёт. К какому
# прогону относится pdb, видно по symbols-win<arch>.txt.
$winDebugFiles = @()
foreach ($arch in @('32', '64')) {
	foreach ($name in @("${project}Win$arch.pdb", "symbols-win$arch.txt")) {
		$file = Join-Path $path "bin$arch\Release\$name"
		if (Test-Path $file) { $winDebugFiles += $file }
		else { Write-Host "пропускаю (нет файла): $file" }
	}
}

# Linux-библиотеки приходят из Linux-артефакта уже с суффиксом версии — так их
# ждёт manifest.xml. Windows-библиотеки приходят без суффикса: добавляем его
# перед расширением (VanessaExtWin32_1-3-9-25.dll), иначе платформа не находит
# файл по пути из манифеста и подключение компоненты молча проваливается.
foreach ($name in @("${project}Win32.dll", "${project}Win64.dll")) {
	$source = Join-Path $path $name
	Assert-File $source "собранный $name"
	$versioned = [System.IO.Path]::GetFileNameWithoutExtension($name) + $postfix +
		[System.IO.Path]::GetExtension($name)
	Rename-Item -Path $source -NewName $versioned -Force
}

$binaries = @(
	"${project}Win32${postfix}.dll",
	"${project}Win64${postfix}.dll",
	"${project}Lin32${postfix}.so",
	"${project}Lin64${postfix}.so"
)

foreach ($name in $binaries) {
	Assert-File (Join-Path $path $name) "файл для AddIn.zip"
}

# .debug появляются только если в контейнере был eu-strip (пакет elfutils),
# поэтому Debug.zip собираем по факту наличия файлов.
foreach ($name in $debugFiles) {
	if (-not (Test-Path (Join-Path $path $name))) {
		Write-Host "пропускаю (нет файла): $name"
	}
}

Assert-File (Join-Path $path 'manifest.xml') 'manifest.xml (его пишет manifest.ps1)'

# Сверка манифеста с содержимым архива. Манифест и имена файлов считаются в двух
# независимых местах — manifest.ps1 на Windows и heredoc в Linux-джобе, — и
# расхождение между ними платформа не считает ошибкой: она просто не находит
# библиотеку по пути из манифеста, компонента не подключается, и прогон
# заканчивается «0 тестов» без причины в логе. Поэтому падаем здесь.
[xml]$manifest = Get-Content (Join-Path $path 'manifest.xml') -Raw -Encoding UTF8
$declared = @($manifest.bundle.component | ForEach-Object { $_.path })
$missing = @($declared | Where-Object { $binaries -notcontains $_ })
if ($missing.Count -gt 0) {
	throw "manifest.xml ссылается на файлы, которых нет в AddIn.zip: $($missing -join ', ')"
}
$undeclared = @($binaries | Where-Object { $declared -notcontains $_ })
if ($undeclared.Count -gt 0) {
	Write-Host "внимание: библиотеки без записи в manifest.xml: $($undeclared -join ', ')"
}

# 3. Итоговые архивы.
$addInZip = Join-Path $path 'AddIn.zip'
if (Test-Path $addInZip) { Remove-Item $addInZip -Force }

$packed = @()
foreach ($name in $binaries) {
	$packed += (Join-Path $path $name)
}
$packed += (Join-Path $path 'manifest.xml')
New-ReproducibleZip $packed $addInZip
Assert-VersionedZipEntries $addInZip

$debugPacked = @()
foreach ($name in $debugFiles) {
	$file = Join-Path $path $name
	if (Test-Path $file) { $debugPacked += $file }
}
$debugPacked += $winDebugFiles
if ($debugPacked.Count -gt 0) {
	$debugZip = Join-Path $path 'Debug.zip'
	New-ReproducibleZip $debugPacked $debugZip
	# У символов правило мягче: pdb не версионируется намеренно (см. выше),
	# а постфикс проверяем только у библиотек с символами — .so.debug.
	Add-Type -AssemblyName System.IO.Compression.FileSystem
	$archive = [System.IO.Compression.ZipFile]::OpenRead($debugZip)
	try {
		foreach ($entry in $archive.Entries) {
			if ($entry.FullName -like '*.so.debug' -and $entry.FullName -notlike "*${postfix}*") {
				throw "в Debug.zip символы без постфикса версии: $($entry.FullName)"
			}
		}
	}
	finally {
		$archive.Dispose()
	}
}
else {
	Write-Host 'пропускаю Debug.zip: символов нет ни для одной платформы'
}

# Хеш AddIn.zip печатается в сводку шага: vanessa-automation хранит SHA256 этого
# файла в lib/packages.json (поле hash, вычисляется в lib/packages.os при
# обновлении релиза). Здесь он нужен, чтобы закрепить значение без скачивания
# файла вручную. Через .NET, а не Get-FileHash: у него нет внешних зависимостей
# и он одинаково доступен в pwsh и в Windows PowerShell 5.1.
$sha = New-Object System.Security.Cryptography.SHA256Managed
$hashBytes = $sha.ComputeHash([System.IO.File]::ReadAllBytes($addInZip))
$sha.Dispose()
$addInHash = -join ($hashBytes | ForEach-Object { $_.ToString('X2') })
Write-Host "AddIn.zip SHA256: $addInHash"
if ($env:GITHUB_STEP_SUMMARY) {
	Add-Content -Path $env:GITHUB_STEP_SUMMARY -Encoding utf8 `
		-Value "AddIn.zip SHA256: ``$addInHash``"
}

# 4. Макеты внешней обработки: компонента и словарь ключевых слов едут внутрь .epf.
$templateDir = Join-Path $path "Example\Templates\$project\Ext"
New-Item -ItemType Directory -Force -Path $templateDir | Out-Null
Copy-Item -Path $addInZip -Destination (Join-Path $templateDir 'Template.bin') -Force

$keywordsDir = Join-Path $path 'Example\Templates\Keywords\Ext'
New-Item -ItemType Directory -Force -Path $keywordsDir | Out-Null
$keywordsZip = Join-Path $path 'keywords.zip'
if (Test-Path $keywordsZip) { Remove-Item $keywordsZip -Force }
Compress-Archive -Path (Join-Path $path 'keywords.json') -DestinationPath $keywordsZip -Force
Copy-Item -Path $keywordsZip -Destination (Join-Path $keywordsDir 'Template.bin') -Force

Write-Host '== Содержимое AddIn.zip'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = [System.IO.Compression.ZipFile]::OpenRead($addInZip)
try {
	foreach ($entry in $archive.Entries) {
		Write-Host ("   {0} ({1} байт)" -f $entry.FullName, $entry.Length)
	}
}
finally {
	$archive.Dispose()
}
