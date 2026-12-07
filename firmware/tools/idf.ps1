# ESP-IDF wrapper for this Windows checkout. The EIM install does not export a
# usable environment from other shells, so set the same variables as its profile:
#   powershell -NoProfile -File firmware\tools\idf.ps1 build
#   powershell -NoProfile -File firmware\tools\idf.ps1 -p COM4 app-flash
param([Parameter(ValueFromRemainingArguments = $true)][string[]]$IdfArgs)

$tools = if ($env:IDF_TOOLS_PATH) { $env:IDF_TOOLS_PATH } else { 'C:\Espressif\tools' }
$idf = if ($env:IDF_PATH) { $env:IDF_PATH } else { 'C:\Espressif\v5.5.3\esp-idf' }
$version = Split-Path (Split-Path $idf -Parent) -Leaf
$python = Join-Path $tools "python\$version\venv"
$gcc = Join-Path $tools 'tools\xtensa-esp-elf\esp-14.2.0_20251107\xtensa-esp-elf\bin'
$cmake = Join-Path $tools 'cmake\3.30.2\bin'
$ninja = Join-Path $tools 'ninja\1.12.1'
$rom = Join-Path $tools 'esp-rom-elfs\20241011'
foreach ($path in $idf, $python, $gcc, $cmake, $ninja, $rom) {
    if (-not (Test-Path $path)) { throw "Missing ESP-IDF tool path $path" }
}
$env:MSYSTEM = $null
$env:IDF_PATH = $idf
$env:IDF_TOOLS_PATH = $tools
$env:IDF_PYTHON_ENV_PATH = $python
$env:ESP_IDF_VERSION = '5.5'
$env:ESP_ROM_ELF_DIR = $rom
$env:PATH = "$gcc;$cmake;$ninja;$python\Scripts;" + $env:PATH
$firmware = Split-Path $PSScriptRoot -Parent
& (Join-Path $python 'Scripts\python.exe') (Join-Path $idf 'tools\idf.py') -C $firmware @IdfArgs
exit $LASTEXITCODE
