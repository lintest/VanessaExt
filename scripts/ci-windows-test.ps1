<#
.SYNOPSIS
    Автотест VanessaExt в тонком клиенте 1С на Windows.

.DESCRIPTION
    Один прогон целиком: фаза install, запуск обработки с /C autotest,
    ожидание с диагностикой (окна, снимок экрана, хвосты логов платформы),
    сбор дампов и вердикт по машинному отчёту tests-report.jsonl (33 теста).

    Скрипт вызывается из build.yml ДВА раза — второй раз, только если первый
    упал (флак хостингового раннера). Поэтому он идемпотентен: каждый прогон
    сам чистит success.txt, логи и dumps.

    Запускать отдельным процессом:

        pwsh -NoProfile -File ./scripts/ci-windows-test.ps1
        $code = $LASTEXITCODE

    Именно отдельным процессом, а не через «&»: при вызове из другого скрипта
    exit завершил бы и вызывающий, и цикл повторов в build.yml не сработал.
    По той же причине вместо throw — явный exit с аннотацией ::error::.

.NOTES
    Код возврата:
      0 — автотест пройден по машинному отчёту;
      1 — клиент не завершился за 10 минут либо отчёт не сошёлся с набором.
    Аварийный выход клиента (0xC0000005 при разрушении уже ПОСЛЕ прогона)
    вердиктом не считается: он даёт ::warning и разбор в артефакте windows-crash.
#>

$exe = Join-Path $PWD 'bin\1cv8ct.exe'
$base = Join-Path $PWD 'database'
$epf = Join-Path $PWD 'VanessaExt.epf'

# Сценарий повторяет AppVeyor: /Execute обработки, а параметр
# /C — ровно «install» или «autotest». Собственная форма Initialize
# сравнивает ПараметрЗапуска со строками целиком, поэтому любые
# добавки («install|<путь>») ломают разбор и открывают MainForm.
Remove-Item 'success.txt','autotest.out','autotest.log','prepare.out',`
  'autotest-install.out' -Force -ErrorAction SilentlyContinue
Remove-Item 'dumps' -Recurse -Force -ErrorAction SilentlyContinue

# Метка старта и включённые дампы WER. Без них аварийный выход клиента
# (0xC0000005 в нативном коде) оставляет в логе только код возврата, и
# виновника приходится угадывать. Стоит это ноль, пока падения нет.
$started = Get-Date
& ./scripts/ci-crash-report.ps1 -Action enable -DumpFolder (Join-Path $PWD 'dumps')

# Фаза install: предустановка компоненты в ExtCompT. Не критична —
# форма тестов подключает компоненту и сама.
$install = Start-Process -FilePath $exe -PassThru `
  -ArgumentList @('ENTERPRISE', '/LRU', '/F', $base,
    '/Execute', $epf, '/C', 'install')
if (-not $install.WaitForExit(180000)) {
  Write-Host '::warning::фаза install не завершилась за 3 минуты, продолжаю без предустановки'
  Get-Process -Name '1cv8*' -ErrorAction SilentlyContinue | ForEach-Object {
    Write-Host ("   {0} pid={1} окно='{2}'" -f $_.ProcessName, $_.Id, $_.MainWindowTitle)
  }
  Get-Content 'autotest-install.out' -Tail 40 -ErrorAction SilentlyContinue
  $install.Kill()
}
else {
  Write-Host "install: код возврата $($install.ExitCode)"
  Get-Content 'autotest-install.out' -ErrorAction SilentlyContinue
}

# Тот же запуск без редиректов: у 1cv8ct.exe нет stdout, а открытый
# pipe не даёт Start-Process увидеть завершение процесса.
$client = Start-Process -FilePath $exe -PassThru `
  -ArgumentList @('ENTERPRISE', '/LRU', '/F', $base,
    '/Execute', $epf, '/C', 'autotest')

# Ожидание с диагностикой: молчаливый WaitForExit(600000) не даёт
# понять, что происходит, пока клиент висит. Раз в 30 с печатаем
# состояние процесса, заголовки его окон и хвосты всех логов —
# по ним видно, встал ли клиент на диалоге или просто медленно идёт.
$deadline = (Get-Date).AddMinutes(10)
$waited = 0

# Если клиент встал на диалоге, из логов это не видно: окно есть,
# но какой в нём текст — неизвестно. Поэтому при каждом опросе
# перечисляем окна всех процессов сеанса и один раз сохраняем снимок
# экрана в артефакт. Текст окна читается через MainWindowTitle: пока этот
# код лежал внутри блочного скаляра YAML, heredoc с C#-кодом рвал скаляр.
# Теперь ограничение снято, но поведение оставлено прежним: заголовков окон
# и снимка экрана хватает, чтобы отличить диалог от медленного прогона.
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
function Save-Screen([string] $path) {
  try {
    $rect = [System.Windows.Forms.SystemInformation]::VirtualScreen
    $bmp = New-Object System.Drawing.Bitmap $rect.Width, $rect.Height
    $graphics = [System.Drawing.Graphics]::FromImage($bmp)
    $graphics.CopyFromScreen($rect.Left, $rect.Top, 0, 0, $bmp.Size)
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $graphics.Dispose()
    $bmp.Dispose()
    Write-Host "   снимок экрана: $path"
  }
  catch {
    Write-Host "   снимок экрана не удался: $($_.Exception.Message)"
  }
}

while (-not $client.HasExited) {
  if (Test-Path 'success.txt') { break }
  Start-Sleep -Seconds 10
  $waited += 10
  if ($waited % 30 -ne 0) { continue }

  Write-Host "== ожидание $waited с"
  Get-Process | Where-Object { $_.MainWindowTitle } | ForEach-Object {
    Write-Host ("   окно: pid={0} {1} '{2}'" -f $_.Id, $_.ProcessName, $_.MainWindowTitle)
  }
  if ($waited -eq 30) { Save-Screen 'screen.png' }
  $proc = Get-Process -Id $client.Id -ErrorAction SilentlyContinue
  if ($proc) {
    Write-Host ("   клиент: cpu={0:N1}с память={1:N0}МБ потоков={2} окно='{3}'" -f `
      $proc.CPU, ($proc.WorkingSet64 / 1MB), $proc.Threads.Count, $proc.MainWindowTitle)
  }
  Get-Process -Name '1cv8*' -ErrorAction SilentlyContinue | ForEach-Object {
    Write-Host ("   {0} pid={1} cpu={2:N1} окно='{3}'" -f `
      $_.ProcessName, $_.Id, $_.CPU, $_.MainWindowTitle)
  }
  foreach ($f in 'autotest.log', 'autotest.err.log', 'autotest.out', 'tests-report.jsonl') {
    Write-Host "   --- $f ---"
    Get-Content $f -Tail 12 -ErrorAction SilentlyContinue
  }
  Write-Host '   --- trace.log (маркеры формы тестов) ---'
  Get-Content 'trace.log' -Tail 20 -ErrorAction SilentlyContinue
  # Лог самой платформы: на Linux именно он дал причину зависания
  # (Unknown form name). На Windows он лежит в LOCALAPPDATA и в консоль
  # не попадает — печатаем хвосты двух свежих файлов.
  $platformLogs = Get-ChildItem `
      "$env:LOCALAPPDATA\1C\1cv8t\logs", "$env:LOCALAPPDATA\1C\1cv8\logs" `
      -Recurse -Filter '*.log' -ErrorAction SilentlyContinue |
    Sort-Object LastWriteTime -Descending | Select-Object -First 2
  foreach ($platformLog in $platformLogs) {
    Write-Host "   --- $($platformLog.FullName) ---"
    Get-Content $platformLog.FullName -Tail 20 -ErrorAction SilentlyContinue
  }
  if ((Get-Date) -gt $deadline) {
    $client.Kill()
    Write-Host '::error::клиент 1С не завершился за 10 минут'
    exit 1
  }
}
$client.WaitForExit()
Write-Host "код возврата клиента: $($client.ExitCode)"
# Дампы и faulting module нужны именно здесь: если процесс умер в
# нативном коде, никакой Попытки в 1С уже не было, и другого источника
# ответа «что чинить» нет.
if ($client.ExitCode -ne 0) {
  & ./scripts/ci-crash-report.ps1 -Action report `
    -DumpFolder (Join-Path $PWD 'dumps') -Since $started
}
# Аварийный выход клиента и отсутствие success.txt — диагностика, а не
# вердикт: процесс умирает при разрушении уже ПОСЛЕ прогона (в прогоне
# 120 — 0xC0000005 при 33 пройденных тестах). Судьбу шага решает
# машинный отчёт ниже.
# success.txt не создаётся и при обычном провале теста, поэтому
# «аварийным завершением» считаем только ненулевой код возврата —
# иначе каждый красный прогон выглядит как краш.
$crashed = $client.ExitCode -ne 0
if ($crashed -or -not (Test-Path 'success.txt')) {
  if ($crashed) {
    Write-Host '--- аварийное завершение клиента ---'
    Write-Host "код возврата клиента: $($client.ExitCode)"
  }
  else {
    Write-Host '--- тесты не прошли: success.txt не создан ---'
  }
  Write-Host "success.txt: $(Test-Path 'success.txt')"
  Write-Host '--- отчёт по тестам ---'
  Get-Content 'tests-report.jsonl' -Encoding UTF8 -ErrorAction SilentlyContinue
  Write-Host '--- вывод клиента ---'
  Get-Content 'autotest.log' -ErrorAction SilentlyContinue | Select-Object -Last 50
  Write-Host '--- ошибки клиента ---'
  Get-Content 'autotest.err.log' -ErrorAction SilentlyContinue | Select-Object -Last 50
  Write-Host '--- trace.log (маркеры формы) ---'
  Get-Content 'trace.log' -ErrorAction SilentlyContinue | Select-Object -Last 40
  # Журнал Application нужен только когда он не пустой: заголовок без
  # содержимого читается как «есть faulting module» и уводит разбор в сторону.
  $faults = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000, 1001;
    StartTime = $started } -ErrorAction SilentlyContinue)
  if ($faults.Count -gt 0) {
    Write-Host '--- журнал Application: faulting module ---'
    $faults | Select-Object -First 3 | ForEach-Object { $_.Message }
  }
}
# warning, а не error: падение при выходе само по себе не делает
# результат тестов ложным. Но молчать о нём нельзя — дефект открыт.
if ($crashed) {
  $msg = "клиент 1С завершился с кодом $($client.ExitCode), success.txt: " +
    "$(Test-Path 'success.txt') — см. trace.log и артефакт windows-crash"
  Write-Host "::warning::$($msg -replace '%', '%25')"
}

# Вердикт по машинному отчёту: 33 теста, ни одного провала.
# Число — размер набора в Autotests.ЗаполнитьНаборТестов на Windows
# (на Linux набор меньше: нет оконных тестов). Недобор так же важен,
# как провал: он означает, что прогон не доехал до конца набора.
python scripts/ci-tests-report.py --format jsonl --input tests-report.jsonl `
  --title 'Автотесты 1С (Windows)' --expect 33
if ($LASTEXITCODE -ne 0) {
  Write-Host ('::error::Автотесты не прошли: причина — в аннотации шага ' +
    'и в сводке прогона')
  exit 1
}
Write-Host 'автотест пройден'
exit 0
