[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')][string]$Configuration = 'Release',
    [switch]$NoKill
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$project = Join-Path $root 'ZBroker.vcxproj'

function Fix-Bom {
    $encoding = New-Object System.Text.UTF8Encoding($true)
    Get-ChildItem -Path $root -Recurse -File |
        Where-Object { $_.Extension -in '.h', '.cpp' -and $_.FullName -notmatch '\\third_party\\' } |
        ForEach-Object {
            $bytes = [IO.File]::ReadAllBytes($_.FullName)
            if ($bytes.Length -eq 0) { return }
            $hasBom = $bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF
            $nonAscii = $false
            foreach ($b in $bytes) { if ($b -gt 0x7F) { $nonAscii = $true; break } }
            if ($nonAscii -and -not $hasBom) {
                $text = [Text.Encoding]::UTF8.GetString($bytes)
                [IO.File]::WriteAllText($_.FullName, $text, $encoding)
            }
        }
}

Write-Host '=== 1/4 BOM ==='
Fix-Bom

Write-Host '=== 2/4 processes ==='
if (-not $NoKill) {
    Get-Process -Name 'ZBroker' -ErrorAction SilentlyContinue | Stop-Process -Force
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) { throw 'Visual Studio C++ tools not found' }
$msbuild = Join-Path $vsPath 'MSBuild\Current\Bin\MSBuild.exe'

$outDir = Join-Path $root "x64\$Configuration"
$intDir = Join-Path $root "x64\obj\$Configuration"
if ($NoKill) {
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    $outDir = Join-Path $root "tmp_fast\no-kill-$stamp"
    $intDir = Join-Path $outDir 'obj'
    New-Item -ItemType Directory -Force -Path $outDir, $intDir | Out-Null
}

Write-Host '=== 3/4 build ==='
& $msbuild $project "/p:Configuration=$Configuration" '/p:Platform=x64' `
    "/p:OutDir=$outDir\" "/p:IntDir=$intDir\" '/m' '/nologo' '/v:minimal'
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$clientProject = Join-Path $root 'ZBrokerClient.vcxproj'
& $msbuild $clientProject "/p:Configuration=$Configuration" '/p:Platform=x64' `
    "/p:OutDir=$outDir\" "/p:IntDir=$(Join-Path $root 'x64\obj\ZBrokerClient\')\" `
    '/m' '/nologo' '/v:minimal'
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host '=== 4/4 tests ==='
& powershell -ExecutionPolicy Bypass -File (Join-Path $root 'tools\run_tests.ps1')
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "OK -> $(Join-Path $outDir 'ZBroker.exe')"
