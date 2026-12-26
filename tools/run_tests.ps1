$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$runId = '{0}-{1}' -f (Get-Date -Format 'yyyyMMdd-HHmmss'), $PID
$outDir = Join-Path $env:TEMP (Join-Path 'zbroker_tests' $runId)
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) { throw 'Visual Studio C++ tools not found' }
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'

$sourceList = @(
    'tests\broker_tests.cpp',
    'src\ActivityModel.cpp',
    'src\Capabilities.cpp',
    'src\Common.cpp',
    'src\ConsoleHost.cpp',
    'src\McpServer.cpp',
    'src\MiniJson.cpp',
    'src\Privilege.cpp',
    'src\Policy.cpp',
    'src\Protocol.cpp',
    'src\Cli.cpp',
    'src\Audit.cpp',
    'src\Security.cpp',
    'src\SystemInfo.cpp',
    'src\SystemOperations.cpp',
    'src\TextCodec.cpp',
    'src\TerminalBuffer.cpp',
    'src\BrokerService.cpp',
    'src\BrokerClient.cpp'
)
$sources = ($sourceList | ForEach-Object { '"' + (Join-Path $root $_) + '"' }) -join ' '
$exe = Join-Path $outDir 'broker_tests.exe'
$objDir = ($outDir -replace '\\', '/') + '/'
$cmd = 'call "' + $vcvars + '" >nul 2>&1 && ' +
    'cl /nologo /std:c++20 /EHsc /W4 /WX /permissive- /utf-8 ' +
    '/DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_WIN32_WINNT=0x0A00 ' +
    '/DZBROKER_TEST_NAMESPACE ' +
    '/I"' + $root + '" ' +
    '/Fe:"' + $exe + '" /Fo:"' + $objDir + '" ' + $sources + ' ' +
    '/link advapi32.lib bcrypt.lib shell32.lib ole32.lib user32.lib'
& cmd /c $cmd
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $exe
exit $LASTEXITCODE
