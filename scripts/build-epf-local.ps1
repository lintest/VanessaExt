#Requires -Version 5.1
<#
.SYNOPSIS
    Локальная сборка VanessaExt.epf и прогон автотестов — повтор шагов appveyor.ps1.

.DESCRIPTION
    Скрипт воспроизводит ту последовательность, которая работала в AppVeyor:

      1. база: CREATEINFOBASE + LoadConfigFromFiles Config + UpdateDBCfg;
      2. AddIn.zip (Win32/Win64 .dll + manifest.xml) кладётся в макет
         Example/Templates/VanessaExt/Ext/Template.bin;
      3. LoadExternalDataProcessorOrReportFromFiles Example.xml -> VanessaExt.epf;
      4. приёмник scripts/ci-results-stub.py (он же пишет app_port.txt),
         запуск 1cv8ct.exe ENTERPRISE ... /C autotest, ожидание success.txt.

    Без шага 2 макет остаётся пустышкой (122 байта), обработка открывается с
    сообщением «библиотека рядом с обработкой: нет» и «Подключение завершено:
    Нет» — ровно то, что видно в trace.log.

    Источник AddIn.zip (по приоритету):
      * -AddIn <путь к AddIn.zip>;
      * уже лежащий Template.bin, если это настоящий zip с manifest.xml;
      * артефакт AddIn.zip из свежего прогона .github/workflows/build.yml
        (нужен GITHUB_TOKEN, репозиторий берётся из origin или -Repo).

.EXAMPLE
    powershell -File scripts\build-epf-local.ps1

.EXAMPLE
    powershell -File scripts\build-epf-local.ps1 -AddIn C:\tmp\AddIn.zip -SkipTests
#>
param(
    # Каталог bin платформы 1С или полный путь к 1cv8t.exe. Пусто — автопоиск.
    [string]$Platform,

    # Какую версию платформы брать при автопоиске. CI собирает и гоняет тесты
    # на ветке platform-8.3.27 (build.yml), и файловая база проекта создана ею же:
    # более новые версии на этой базе падают на LoadConfigFromFiles.
    [string]$PlatformVersion = '8.3.27',

    # Готовый AddIn.zip. Пусто — взять текущий макет или скачать артефакт GHA.
    [string]$AddIn,

    # Файловая база. По умолчанию <корень репозитория>\database.
    [string]$Database,

    # Репозиторий для скачивания артефакта, если не задан -AddIn.
    [string]$Repo,

    # Не запускать автотесты: только собрать .epf.
    [switch]$SkipTests,

    # Сколько секунд ждать success.txt.
    [int]$TestTimeoutSec = 900,

    # Заново создать базу, даже если она уже есть.
    [switch]$RebuildBase
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$project = 'VanessaExt'
$epf = Join-Path $root "$project.epf"
$template = Join-Path $root 'Example\Templates\VanessaExt\Ext\Template.bin'
$exampleXml = Join-Path $root 'Example.xml'
$configDir = Join-Path $root 'Config'

if (-not $Database) { $Database = Join-Path $root 'database' }

function Write-Step([string]$Text) {
    Write-Host ''
    Write-Host "== $Text" -ForegroundColor Cyan
}

function Fail([string]$Text) {
    Write-Host "ОШИБКА: $Text" -ForegroundColor Red
    exit 1
}

function Read-LogFile([string]$Path) {
    if (Test-Path $Path) {
        $text = (Get-Content -Path $Path -Raw -Encoding UTF8)
        if ($text) { return $text.Trim() }
    }
    return ''
}

# ---------------------------------------------------------------- платформа
function Resolve-Platform {
    param([string]$Spec, [string]$VersionPrefix)

    if ($Spec) {
        if (Test-Path $Spec -PathType Leaf) { return $Spec }
        $candidate = Join-Path $Spec '1cv8t.exe'
        if (Test-Path $candidate) { return $candidate }
        Fail "в -Platform нет ни 1cv8t.exe, ни каталога bin: $Spec"
    }

    $roots = @(
        (Join-Path ${env:ProgramFiles(x86)} '1cv8t'),
        (Join-Path $env:ProgramFiles '1cv8t')
    ) | Where-Object { $_ -and (Test-Path $_) }

    $found = @(foreach ($r in $roots) {
        Get-ChildItem -Path $r -Directory |
            Where-Object { $_.Name -like "$VersionPrefix*" } |
            ForEach-Object { Join-Path $_.FullName 'bin\1cv8t.exe' } |
            Where-Object { Test-Path $_ }
    })

    if ($found.Count -eq 0) {
        # Ничего подходящего по версии — берём самый свежий и предупреждаем:
        # на чужой версии база проекта может не открыться.
        $found = @(foreach ($r in $roots) {
            Get-ChildItem -Path $r -Directory |
                ForEach-Object { Join-Path $_.FullName 'bin\1cv8t.exe' } |
                Where-Object { Test-Path $_ }
        })
        if ($found.Count -eq 0) {
            Fail 'платформа 1С не найдена: задайте -Platform <каталог bin>'
        }
        Write-Host "ВНИМАНИЕ: платформы $VersionPrefix нет, беру свежую из установленных" -ForegroundColor Yellow
    }

    # Самый свежий по версии каталога: 8.3.27.2342 > 8.3.27.1900.
    return ($found | Sort-Object {
        $dir = Split-Path (Split-Path $_ -Parent) -Parent
        [version](Split-Path $dir -Leaf)
    } -Descending | Select-Object -First 1)
}

$platformExe = Resolve-Platform $Platform $PlatformVersion
$platformBin = Split-Path $platformExe -Parent
$thick = $platformExe
$thin = Join-Path $platformBin '1cv8ct.exe'
if (-not (Test-Path $thin)) {
    $thin = Join-Path $platformBin '1cv8c.exe'
}
if (-not (Test-Path $thin)) {
    Fail "рядом с $platformExe нет клиента (1cv8ct.exe / 1cv8c.exe)"
}

$version = (Get-Content -Path (Join-Path $root 'VERSION') -Raw).Trim()

Write-Host "репозиторий: $root"
Write-Host "платформа:   $platformBin"
Write-Host "версия:      $version (из VERSION)"
Write-Host "база:        $Database"

# ---------------------------------------------------------------- база
function Invoke-Designer {
    param([string[]]$Arguments, [string]$OutFile, [string]$What)

    $all = @('DESIGNER') + $Arguments + @(
        "/Out", $OutFile, '/DisableStartupDialogs', '/DisableStartupMessages')

    $process = Start-Process -FilePath $thick -ArgumentList $all -Wait -PassThru -NoNewWindow
    $text = Read-LogFile $OutFile
    if ($process.ExitCode -ne 0) {
        Fail "${What}: код $($process.ExitCode). $text"
    }
    if ($text) { Write-Host "   $text" -ForegroundColor DarkGray }
    return $text
}

$baseFile = Join-Path $Database '1Cv8.1CD'
$createOut = Join-Path $env:TEMP 'vanessaext-create.txt'
$loadOut = Join-Path $env:TEMP 'vanessaext-loadcfg.txt'

if ($RebuildBase -and (Test-Path $Database)) {
    Write-Step 'Удаляю старую базу'
    Remove-Item -Path $Database -Recurse -Force
}

if (-not (Test-Path $baseFile)) {
    Write-Step "Создаю базу $Database"
    if (-not (Test-Path $Database)) { New-Item -ItemType Directory -Path $Database | Out-Null }
    # Синтаксис платформы: значение параметра в кавычках, а не весь аргумент.
    Invoke-Designer -Arguments @('CREATEINFOBASE', "File=`"$Database`"") -OutFile $createOut -What 'CREATEINFOBASE' | Out-Null
    if (-not (Test-Path $baseFile)) {
        Fail "база не создана: $baseFile отсутствует. $(Read-LogFile $createOut)"
    }
} else {
    Write-Host 'база уже есть, переиспользую'
}

Write-Step 'Загружаю конфигурацию из Config'
Invoke-Designer -Arguments @("/F$Database", '/LoadConfigFromFiles', $configDir, '/UpdateDBCfg') `
    -OutFile $loadOut -What 'LoadConfigFromFiles' | Out-Null

# ---------------------------------------------------------------- AddIn.zip
function Test-AddInZip {
    param([string]$Path)

    if (-not (Test-Path $Path)) { return $false }
    if ((Get-Item $Path).Length -lt 1MB) { return $false }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    try {
        $zip = [System.IO.Compression.ZipFile]::OpenRead($Path)
        try {
            $hasManifest = @($zip.Entries | Where-Object { $_.FullName -eq 'manifest.xml' }).Count -gt 0
            $hasBinary = @($zip.Entries | Where-Object { $_.Name -match '\.(dll|so)$' }).Count -gt 0
            return ($hasManifest -and $hasBinary)
        } finally { $zip.Dispose() }
    } catch {
        return $false
    }
}

function Get-AddInFromGitHub {
    param([string]$Repository)

    if (-not $env:GITHUB_TOKEN) {
        Fail 'нет GITHUB_TOKEN — укажите -AddIn <путь к AddIn.zip>'
    }

    $headers = @{
        Authorization = "Bearer $env:GITHUB_TOKEN"
        'User-Agent'  = 'vanessaext-local'
        Accept        = 'application/vnd.github+json'
    }

    Write-Host "ищу артефакт AddIn.zip в прогонах $Repository"
    $runs = Invoke-RestMethod -Headers $headers `
        -Uri "https://api.github.com/repos/$Repository/actions/workflows/build.yml/runs?per_page=40"

    foreach ($run in $runs.workflow_runs) {
        $artifacts = Invoke-RestMethod -Headers $headers `
            -Uri "https://api.github.com/repos/$Repository/actions/runs/$($run.id)/artifacts"
        $artifact = $artifacts.artifacts | Where-Object { $_.name -eq 'AddIn.zip' } | Select-Object -First 1
        if (-not $artifact) { continue }

        Write-Host "   прогон $($run.id) ($($run.created_at), $($run.head_branch), $($run.conclusion))"
        $outer = Join-Path $env:TEMP 'vanessaext-artifact.zip'
        Invoke-WebRequest -Headers $headers -Uri $artifact.archive_download_url -OutFile $outer

        # GitHub отдаёт артефакт как zip, внутри которого лежит сам AddIn.zip.
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $zip = [System.IO.Compression.ZipFile]::OpenRead($outer)
        try {
            $inner = $zip.Entries | Where-Object { $_.Name -eq 'AddIn.zip' } | Select-Object -First 1
            if (-not $inner) { Fail "в артефакте прогона $($run.id) нет AddIn.zip" }
            $result = Join-Path $env:TEMP 'vanessaext-AddIn.zip'
            [System.IO.Compression.ZipFileExtensions]::ExtractToFile($inner, $result, $true)
        } finally { $zip.Dispose() }

        return $result
    }

    Fail 'ни в одном из 40 последних прогонов build.yml нет артефакта AddIn.zip'
}

if ($AddIn) {
    if (-not (Test-Path $AddIn)) { Fail "файл не найден: $AddIn" }
    $addInPath = (Resolve-Path $AddIn).Path
    Write-Step "AddIn.zip: явно задан ($addInPath)"
} elseif (Test-AddInZip $template) {
    $addInPath = $template
    Write-Step "AddIn.zip: уже лежит в макете ($((Get-Item $template).Length) байт)"
} else {
    if (-not $Repo) {
        $url = (& git -C $root remote get-url origin) 2>$null
        if ($url -match 'github\.com[:/](?<repo>[^/]+/[^/.]+)') {
            $Repo = $Matches['repo']
        } else {
            $Repo = 'lintest/VanessaExt'
        }
    }
    Write-Step "AddIn.zip: скачиваю из GitHub Actions ($Repo)"
    $addInPath = Get-AddInFromGitHub $Repo
}

$templateDir = Split-Path $template -Parent
if (-not (Test-Path $templateDir)) { New-Item -ItemType Directory -Path $templateDir -Force | Out-Null }

$addInFull = (Resolve-Path $addInPath).ProviderPath
$templateFull = if (Test-Path $template) { (Resolve-Path $template).ProviderPath } else { $template }
if ($addInFull -ne $templateFull) {
    Copy-Item -Path $addInFull -Destination $template -Force
}
Write-Host "   макет: $template ($((Get-Item $template).Length) байт)"

# ---------------------------------------------------------------- .epf
Write-Step 'Собираю VanessaExt.epf'
$epfOut = Join-Path $env:TEMP 'vanessaext-epf.txt'
Invoke-Designer -Arguments @("/F$Database", '/LoadExternalDataProcessorOrReportFromFiles',
    $exampleXml, $epf) -OutFile $epfOut -What 'LoadExternalDataProcessorOrReportFromFiles' | Out-Null

if (-not (Test-Path $epf)) { Fail "не собран $epf" }
$epfSize = (Get-Item $epf).Length
Write-Host "   $epf ($epfSize байт)"
if ($epfSize -lt 1MB) {
    Write-Host '   ВНИМАНИЕ: .epf меньше 1 МБ — похоже, макет пустой' -ForegroundColor Yellow
}

if ($SkipTests) {
    Write-Host ''
    Write-Host 'Автотесты пропущены (-SkipTests).' -ForegroundColor Yellow
    exit 0
}

# ---------------------------------------------------------------- автотест
$stub = Join-Path $root 'scripts\ci-results-stub.py'
if (-not (Test-Path $stub)) { Fail "нет приёмника результатов: $stub" }

$python = (Get-Command python -ErrorAction SilentlyContinue)
if (-not $python) { $python = (Get-Command py -ErrorAction SilentlyContinue) }
if (-not $python) { Fail 'не найден python (нужен для scripts/ci-results-stub.py)' }

$appPort = Join-Path $root 'app_port.txt'
$success = Join-Path $root 'success.txt'
$trace = Join-Path $root 'trace.log'
$report = Join-Path $root 'tests-report.log'
$stubLog = Join-Path $env:TEMP 'vanessaext-stub.log'

foreach ($stale in @($appPort, $success, $trace, $report)) {
    if (Test-Path $stale) { Remove-Item $stale -Force }
}

Write-Step 'Поднимаю приёмник результатов'
$stubProcess = Start-Process -FilePath $python.Source `
    -ArgumentList @($stub, '--output-dir', $root) `
    -PassThru -WindowStyle Hidden -RedirectStandardOutput $stubLog

try {
    $deadline = (Get-Date).AddSeconds(30)
    while (-not (Test-Path $appPort)) {
        if ((Get-Date) -gt $deadline) { Fail "приёмник не создал app_port.txt (см. $stubLog)" }
        Start-Sleep -Milliseconds 300
    }
    Write-Host "   порт: $((Get-Content $appPort -Raw).Trim())"

    Write-Step 'Прогон автотестов (/C autotest)'
    $clientArgs = @(
        'ENTERPRISE', '/LRU', "/F$Database",
        '/Execute', $epf, '/C', 'autotest',
        '/Out', (Join-Path $env:TEMP 'vanessaext-client.txt'),
        '/DisableStartupDialogs', '/DisableStartupMessages'
    )
    $client = Start-Process -FilePath $thin -ArgumentList $clientArgs -PassThru

    $deadline = (Get-Date).AddSeconds($TestTimeoutSec)
    while ((Get-Date) -lt $deadline) {
        if ((Test-Path $success) -or $client.HasExited) { break }
        Start-Sleep -Milliseconds 500
    }

    if (-not $client.HasExited) { $client.Kill() }
} finally {
    if (-not $stubProcess.HasExited) { $stubProcess.Kill() }
}

Write-Step 'trace.log'
if (Test-Path $trace) {
    Get-Content $trace -Encoding UTF8 | ForEach-Object { Write-Host "   $_" }
} else {
    Write-Host '   нет trace.log — клиент не дошёл до кода обработки' -ForegroundColor Yellow
}

Write-Step 'tests-report.log'
if (Test-Path $report) {
    # Файлы пишет 1С и приёмник в UTF-8, а Get-Content в PowerShell 5.1 по
    # умолчанию читает ANSI — без -Encoding UTF8 кириллица превращается в кракозябры.
    $lines = Get-Content $report -Encoding UTF8
    $failed = @($lines | Where-Object { $_ -match '^(Failed|Error|Running)\s' })
    if ($failed.Count -gt 0) {
        Write-Host '   проваленные:' -ForegroundColor Red
        $failed | ForEach-Object { Write-Host "   $_" -ForegroundColor Red }
    }
    Write-Host "   $($lines[-1])"
} else {
    Write-Host '   нет tests-report.log — тесты не стартовали' -ForegroundColor Yellow
}

if (-not (Test-Path $success)) {
    Fail "автотесты не завершились успехом (success.txt нет). Отчёт: $report"
}

Write-Host ''
Write-Host 'Готово: .epf собран, автотесты пройдены.' -ForegroundColor Green
exit 0
