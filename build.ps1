[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')][string]$Configuration = 'Release',
    [switch]$NoKill,
    [switch]$SkipTests,
    [switch]$FixEncoding
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$project = Join-Path $root 'ZBroker.vcxproj'

function Check-SourceEncoding([bool]$fix) {
    $utf8Bom = New-Object System.Text.UTF8Encoding($true)
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    $missing = @()
    $fixed = @()
    $invalid = @()
    Get-ChildItem -Path (Join-Path $root 'src'), (Join-Path $root 'tests') -Recurse -File |
        Where-Object { $_.Extension -in '.h', '.cpp' } |
        ForEach-Object {
            $bytes = [IO.File]::ReadAllBytes($_.FullName)
            $hasBom = $bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and
                $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF
            if ($hasBom) { return }
            if ($fix) {
                $text = [Text.Encoding]::UTF8.GetString($bytes)
                [IO.File]::WriteAllText($_.FullName, $text, $utf8Bom)
                $fixed += $_.FullName
            } else {
                $missing += $_.FullName
            }
        }

    $docRoots = @($root, (Join-Path $root 'tools'), (Join-Path $root 'dsh-plugin'))
    foreach ($docRoot in $docRoots) {
        if (-not (Test-Path -LiteralPath $docRoot)) { continue }
        Get-ChildItem -Path $docRoot -File |
            Where-Object { $_.Extension -in '.md', '.ps1' } |
            ForEach-Object {
                $bytes = [IO.File]::ReadAllBytes($_.FullName)
                $hasBom = $bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and
                    $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF
                if (-not $hasBom) { return }
                if ($fix) {
                    $text = [Text.Encoding]::UTF8.GetString($bytes, 3, $bytes.Length - 3)
                    [IO.File]::WriteAllText($_.FullName, $text, $utf8NoBom)
                    $fixed += $_.FullName
                } else {
                    $invalid += $_.FullName
                }
            }
    }
    if ($fix) {
        foreach ($path in $fixed) {
            Write-Host "fixed encoding: $path"
        }
    }
    if ($missing.Count -gt 0 -or $invalid.Count -gt 0) {
        $details = @()
        foreach ($path in $missing) {
            $details += "missing UTF-8 BOM: $path"
        }
        foreach ($path in $invalid) {
            $details += "unexpected BOM: $path"
        }
        throw ($details -join [Environment]::NewLine) +
            [Environment]::NewLine +
            'Run build.ps1 -FixEncoding to repair encoding metadata.'
    }
}

Write-Host '=== 1/4 source encoding ==='
Check-SourceEncoding ([bool]$FixEncoding.IsPresent)

$outDir = if ($Configuration -eq 'Release') {
    Join-Path $root 'dist'
} else {
    Join-Path $root 'x64\Debug'
}
$intDir = Join-Path $root "x64\obj\$Configuration"
if ($NoKill) {
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    $outDir = Join-Path $root "tmp_fast\no-kill-$stamp"
    $intDir = Join-Path $outDir 'obj'
    New-Item -ItemType Directory -Force -Path $outDir, $intDir | Out-Null
} else {
    Write-Host '=== 2/4 release output ==='
    $targetExe = [IO.Path]::GetFullPath((Join-Path $outDir 'ZBroker.exe'))
    $running = Get-Process -Name 'ZBroker' -ErrorAction SilentlyContinue
    foreach ($process in $running) {
        $processPath = $null
        try { $processPath = $process.Path } catch { }
        if (-not $processPath) { continue }
        if ([IO.Path]::GetFullPath($processPath) -ieq $targetExe) {
            Stop-Process -Id $process.Id -Force
        }
    }
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) { throw 'Visual Studio C++ tools not found' }
$msbuild = Join-Path $vsPath 'MSBuild\Current\Bin\MSBuild.exe'

Write-Host '=== 3/4 build ==='
$msbuildArgs = @(
    $project,
    "/p:Configuration=$Configuration",
    '/p:Platform=x64',
    "/p:OutDir=$outDir\",
    "/p:IntDir=$intDir\",
    '/m',
    '/nologo',
    '/v:minimal'
)
if ($Configuration -eq 'Release') {
    $msbuildArgs += '/p:DebugSymbols=false'
    $msbuildArgs += '/p:DebugType=None'
}
& $msbuild @msbuildArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if (-not $NoKill) {
    $legacyOutputs = @(
        'ZBrokerClient.exe', 'ZBrokerClient.pdb', 'ZBrokerClient.ilk',
        'ZBroker.pdb', 'ZBroker.ilk', 'ZBroker.exp', 'ZBroker.lib'
    )
    foreach ($name in $legacyOutputs) {
        $legacyPath = [IO.Path]::GetFullPath((Join-Path $outDir $name))
        $allowedRoot = [IO.Path]::GetFullPath($outDir) + [IO.Path]::DirectorySeparatorChar
        if ($legacyPath.StartsWith($allowedRoot, [StringComparison]::OrdinalIgnoreCase) -and
            (Test-Path -LiteralPath $legacyPath -PathType Leaf)) {
            Remove-Item -LiteralPath $legacyPath -Force
        }
    }
}

if (-not $SkipTests) {
    Write-Host '=== 4/4 tests ==='
    & powershell -ExecutionPolicy Bypass -File (Join-Path $root 'tools\run_tests.ps1')
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
} else {
    Write-Host '=== 4/4 tests skipped ==='
}

Write-Host "OK -> $(Join-Path $outDir 'ZBroker.exe')"
