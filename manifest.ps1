Param (
    [string]$project = $env:PROJECT_NAME,
    [string]$version = $env:BUILD_VERSION
)

# Из GitHub Actions (.github/workflows/build.yml) вызывается с явными -project и
# -version. Значения по умолчанию — для ручного запуска: проект берётся из
# PROJECT_NAME, версия — из файла VERSION, дополненная до четырёх чисел.
if (-not $project) { $project = 'VanessaExt' }
if (-not $version) {
    $version = (Get-Content (Join-Path $PSScriptRoot 'VERSION') -Raw).Trim()
}

# Дополняем до четырёх чисел независимо от источника: VERSION хранит базу из
# трёх (1.4.0), номер сборки добавляет ci-version.sh. Если в VERSION останется
# два числа (1.5), версия придёт сюда трёхкомпонентной, $v4 окажется пустым — и
# version.h получит «#define VERSION_BUILD» без значения, на котором падает
# компиляция AddInNative.rc. Заодно проверяем числовой формат: опечатка в VERSION
# должна валить упаковку, а не превращаться в путь с мусором в манифесте.
$parts = @($version -split '\.')
if ($parts | Where-Object { $_ -notmatch '^\d+$' }) {
    throw "версия должна состоять из чисел через точку, получено: '$version'"
}
while ($parts.Count -lt 4) { $parts += '0' }
$version = $parts -join '.'

$postfix = '_' + $version -replace '\.','-'
$v1,$v2,$v3,$v4 = $version.split('.')
Set-Content 'version.h' "#define VER_FILENAME $project"
Add-Content 'version.h' "#define VERSION_FULL $version"
Add-Content 'version.h' "#define VERSION_MAJOR     $v1"
Add-Content 'version.h' "#define VERSION_MINOR     $v2"
Add-Content 'version.h' "#define VERSION_REVISION  $v3"
Add-Content 'version.h' "#define VERSION_BUILD     $v4"

$encoding = [System.Text.Encoding]::UTF8
$writer = New-Object System.XMl.XmlTextWriter('./manifest.xml', $encoding)
$writer.Formatting = 'Indented'
$writer.Indentation = 1
$writer.IndentChar = "`t"
$writer.WriteStartDocument()
$writer.WriteStartElement('bundle')
$writer.WriteAttributeString('xmlns', 'http://v8.1c.ru/8.2/addin/bundle')

$writer.WriteStartElement('component')
$writer.WriteAttributeString('type', 'native')
$writer.WriteAttributeString('os', 'Windows')
$writer.WriteAttributeString('arch', 'i386')
$writer.WriteAttributeString('path', "${project}Win32${postfix}.dll")
$writer.WriteEndElement();

$writer.WriteStartElement('component')
$writer.WriteAttributeString('type', 'native')
$writer.WriteAttributeString('os', 'Windows')
$writer.WriteAttributeString('arch', 'x86_64')
$writer.WriteAttributeString('path', "${project}Win64${postfix}.dll")
$writer.WriteEndElement();

$writer.WriteStartElement('component')
$writer.WriteAttributeString('type', 'native')
$writer.WriteAttributeString('os', 'Linux')
$writer.WriteAttributeString('arch', 'i386')
$writer.WriteAttributeString('path', "${project}Lin32${postfix}.so")
$writer.WriteEndElement();

$writer.WriteStartElement('component')
$writer.WriteAttributeString('type', 'native')
$writer.WriteAttributeString('os', 'Linux')
$writer.WriteAttributeString('arch', 'x86_64')
$writer.WriteAttributeString('path', "${project}Lin64${postfix}.so")
$writer.WriteEndElement();

$writer.WriteEndElement();
$writer.WriteEndDocument()
$writer.Flush()
$writer.Close()
