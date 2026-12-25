$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$outDir = Join-Path $env:TEMP 'zbroker_tests'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) { throw 'Visual Studio C++ tools not found' }
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'

$source = Join-Path $root 'tests\broker_tests.cpp'
$exe = Join-Path $outDir 'broker_tests.exe'
$cmd = 'call "' + $vcvars + '" >nul 2>&1 && cd /d "' + $root + '" && ' +
    'cl /nologo /std:c++20 /EHsc /W3 /permissive- /utf-8 /DUNICODE /D_UNICODE ' +
    '/I"' + $root + '" /Fe"' + $exe + '" /Fo"' + ($outDir -replace '\\', '/') + '/" "' +
    $source + '" ' +
    '/link advapi32.lib'
& cmd /c $cmd
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $exe
exit $LASTEXITCODE
