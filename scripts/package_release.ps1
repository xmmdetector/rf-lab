param(
    [switch]$SkipBuild,
    [switch]$SkipTests
)

$ErrorActionPreference = 'Stop'

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$BuildDir = Join-Path $RepoRoot 'build'
$BinDir   = Join-Path $BuildDir 'bin'
$StudioDir = Join-Path $RepoRoot 'apps\rflab-studio'
$ReleaseDir = Join-Path $RepoRoot 'release'
$PortableStage = Join-Path $ReleaseDir 'RF-Lab-Studio-win64'
$SourceStage   = Join-Path $ReleaseDir 'RF-Lab-source'
$PortableZip   = Join-Path $ReleaseDir 'RF-Lab-Studio-win64.zip'
$SourceZip     = Join-Path $ReleaseDir 'RF-Lab-source.zip'

Write-Host "=== RF Lab Release Packager ==="
Write-Host "RepoRoot: $RepoRoot"

if (-not $SkipBuild) {
    Write-Host "`n[1/5] Building RF Lab Studio frontend (air-gapped dist)..."
    Push-Location $StudioDir
    try {
        cmd /c 'npx tsc --noEmit && npm run build'
        if ($LASTEXITCODE -ne 0) { throw "Studio frontend build failed (exit $LASTEXITCODE)" }
    } finally {
        Pop-Location
    }

    Write-Host "`n[2/5] Building C++20 Release targets (MSVC 2022 + Ninja)..."
    $vcvars = 'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat'
    if (-not (Test-Path $vcvars)) {
        throw "vcvars64.bat not found at $vcvars"
    }
    cmd /c "`"$vcvars`" && cmake --build `"$BuildDir`" --parallel"
    if ($LASTEXITCODE -ne 0) { throw "C++ build failed (exit $LASTEXITCODE)" }
}

if (-not $SkipTests) {
    Write-Host "`n[3/5] Running full CTest suite..."
    ctest --test-dir $BuildDir --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "CTest failed (exit $LASTEXITCODE)" }
}

Write-Host "`n[4/5] Staging portable Windows release + clean source archive..."
if (Test-Path $ReleaseDir) { Remove-Item -Recurse -Force $ReleaseDir }
New-Item -ItemType Directory -Path $PortableStage -Force | Out-Null
New-Item -ItemType Directory -Path $SourceStage -Force | Out-Null

# Copy compiled binaries
$RequiredBins = @(
    'rflab-studio.exe',
    'rflab-server.exe',
    'rflab-cli.exe',
    'rflab_core.dll',
    'sample_custom_driver.dll'
)
foreach ($bin in $RequiredBins) {
    $src = Join-Path $BinDir $bin
    if (-not (Test-Path $src)) { throw "Missing required binary: $src" }
    Copy-Item $src -Destination (Join-Path $PortableStage $bin) -Force
}

# Bundle official VS 2022 x64 CRT redistributables app-locally for clean lab PCs
$crtRoot = 'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Redist\MSVC'
if (Test-Path $crtRoot) {
    $crtDir = Get-ChildItem $crtRoot -Recurse -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match '\\x64\\Microsoft\.VC143\.CRT$' -and $_.FullName -notmatch '\\onecore\\' } |
        Sort-Object FullName -Descending |
        Select-Object -First 1
    if ($crtDir) {
        foreach ($dll in @('vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll', 'msvcp140_1.dll', 'msvcp140_2.dll')) {
            $dllPath = Join-Path $crtDir.FullName $dll
            if (Test-Path $dllPath) {
                Copy-Item $dllPath -Destination (Join-Path $PortableStage $dll) -Force
            }
        }
        Write-Host "Bundled app-local VC143 CRT DLLs from $($crtDir.FullName)"
    }
}

# Copy 202 instrument profiles, compiled air-gapped studio UI, and C11/Python SDK
Copy-Item (Join-Path $RepoRoot 'profiles') -Destination (Join-Path $PortableStage 'profiles') -Recurse -Force
Copy-Item (Join-Path $StudioDir 'dist')    -Destination (Join-Path $PortableStage 'studio')   -Recurse -Force

$SdkOut = Join-Path $PortableStage 'sdk'
New-Item -ItemType Directory -Path (Join-Path $SdkOut 'python') -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $SdkOut 'examples') -Force | Out-Null
Copy-Item (Join-Path $RepoRoot 'sdk\rflab_capi.h')   -Destination (Join-Path $SdkOut 'rflab_capi.h') -Force
Copy-Item (Join-Path $RepoRoot 'sdk\rflab_plugin.h') -Destination (Join-Path $SdkOut 'rflab_plugin.h') -Force
Copy-Item (Join-Path $RepoRoot 'sdk\python\rflab.py') -Destination (Join-Path $SdkOut 'python\rflab.py') -Force
Copy-Item (Join-Path $RepoRoot 'sdk\examples\sample_custom_driver.c') -Destination (Join-Path $SdkOut 'examples\sample_custom_driver.c') -Force

# Launcher batch file & portable README
@"
@echo off
cd /d "%~dp0"
start "" "%~dp0rflab-studio.exe" %*
"@ | Set-Content -Path (Join-Path $PortableStage 'Launch RF Lab Studio.bat') -Encoding ASCII

@"
RF Lab Studio — Portable Windows x64 Release
============================================

Quick Start (Zero Install):
  1. Unzip this folder anywhere (e.g., C:\Users\Administrator\rf-lab-studio\).
  2. Double-click "Launch RF Lab Studio.bat" or run ".\rflab-studio.exe".
  3. RF Lab Studio automatically starts its security-hardened loopback server
     and a 14-instrument virtual RF bench sandbox with 202 driver profiles.

CLI & MCP Usage:
  - Smoke test:         .\rflab-studio.exe --smoke-test
  - Headless demo:      .\rflab-cli.exe demo --out .\demo_out
  - List 202 profiles:  .\rflab-cli.exe profiles
  - MCP stdio server:   .\rflab-server.exe --mcp
  - Python C-ABI SDK:   python .\sdk\python\rflab.py

Security Defaults:
  - Loopback-only (127.0.0.1), 256-bit CSPRNG session token, strict CSP.
  - Zero external CDN requests (100% air-gapped).
  - MCP starts disarmed (read-only) with immutable hardware safety ceilings.
"@ | Set-Content -Path (Join-Path $PortableStage 'README.txt') -Encoding UTF8

# Generate SHA256SUMS.txt inside portable bundle
$hashLines = Get-ChildItem $PortableStage -Recurse -File | Sort-Object FullName | ForEach-Object {
    $h = (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    $rel = $_.FullName.Substring($PortableStage.Length + 1).Replace('\', '/')
    "$h  $rel"
}
$hashLines | Set-Content -Path (Join-Path $PortableStage 'SHA256SUMS.txt') -Encoding ASCII

# Stage clean source-only repository (no build/, node_modules/, dist/, release/, __pycache__/)
Copy-Item (Join-Path $RepoRoot 'CMakeLists.txt') -Destination (Join-Path $SourceStage 'CMakeLists.txt') -Force
Copy-Item (Join-Path $RepoRoot '.gitignore')     -Destination (Join-Path $SourceStage '.gitignore')     -Force
Copy-Item (Join-Path $RepoRoot 'README.md')      -Destination (Join-Path $SourceStage 'README.md')      -Force
foreach ($dir in @('cmake', 'libs', 'profiles', 'sdk', 'tests', 'scripts')) {
    Copy-Item (Join-Path $RepoRoot $dir) -Destination (Join-Path $SourceStage $dir) -Recurse -Force
}
# Remove any __pycache__ from staged source
Get-ChildItem $SourceStage -Recurse -Directory -Filter '__pycache__' -ErrorAction SilentlyContinue |
    Remove-Item -Recurse -Force

New-Item -ItemType Directory -Path (Join-Path $SourceStage 'apps') -Force | Out-Null
Copy-Item (Join-Path $RepoRoot 'apps\rflab-cli')    -Destination (Join-Path $SourceStage 'apps\rflab-cli')    -Recurse -Force
Copy-Item (Join-Path $RepoRoot 'apps\rflab-server') -Destination (Join-Path $SourceStage 'apps\rflab-server') -Recurse -Force
$StudioStage = Join-Path $SourceStage 'apps\rflab-studio'
New-Item -ItemType Directory -Path $StudioStage -Force | Out-Null
foreach ($item in @('index.html', 'package.json', 'package-lock.json', 'tsconfig.json', 'vite.config.ts', 'src')) {
    Copy-Item (Join-Path $StudioDir $item) -Destination (Join-Path $StudioStage $item) -Recurse -Force
}

Compress-Archive -Path $PortableStage -DestinationPath $PortableZip -Force
Compress-Archive -Path $SourceStage   -DestinationPath $SourceZip   -Force

# Remove unpacked staging directories so release/ stays clean
Remove-Item -Recurse -Force $PortableStage
Remove-Item -Recurse -Force $SourceStage

Write-Host "`n[5/5] Verifying portable zip in an isolated temp folder outside repo..."
$TempVerify = Join-Path $env:TEMP ("rflab-verify-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
try {
    Expand-Archive -Path $PortableZip -DestinationPath $TempVerify -Force
    $Extracted = Join-Path $TempVerify 'RF-Lab-Studio-win64'

    # Scan every shipped file (including binaries!) for leaked username strings
    $leakHits = @()
    Get-ChildItem $Extracted -Recurse -File | ForEach-Object {
        $bytes = [System.IO.File]::ReadAllBytes($_.FullName)
        $ascii = [System.Text.Encoding]::ASCII.GetString($bytes)
        if ($ascii -match '(?i)kinga') {
            $leakHits += $_.FullName.Substring($Extracted.Length + 1)
        }
    }
    if ($leakHits.Count -gt 0) {
        throw "Path/username leak detected in portable package: $($leakHits -join ', ')"
    }
    Write-Host "Zero personal path leaks verified across all portable files & binaries."

    Push-Location $Extracted
    try {
        & (Join-Path $Extracted 'rflab-studio.exe') --smoke-test
        if ($LASTEXITCODE -ne 0) { throw "Portable rflab-studio.exe --smoke-test failed (exit $LASTEXITCODE)" }

        $cliOut = & (Join-Path $Extracted 'rflab-cli.exe') profiles
        if ($LASTEXITCODE -ne 0) { throw "Portable rflab-cli.exe profiles failed (exit $LASTEXITCODE)" }
        if (($cliOut -join "`n") -notmatch 'Total loaded profiles:\s*202') {
            throw "Portable rflab-cli.exe did not load 202 profiles"
        }
        Write-Host "Portable rflab-cli.exe loaded 202 profiles cleanly."
    } finally {
        Pop-Location
    }
} finally {
    if (Test-Path $TempVerify) { Remove-Item -Recurse -Force $TempVerify }
}

$pSize = [math]::Round((Get-Item $PortableZip).Length / 1MB, 2)
$sSize = [math]::Round((Get-Item $SourceZip).Length / 1MB, 2)
Write-Host "`n=== PACKAGING COMPLETE ==="
Write-Host "Portable Windows App : $PortableZip ($pSize MB)"
Write-Host "Clean Source Archive : $SourceZip ($sSize MB)"
