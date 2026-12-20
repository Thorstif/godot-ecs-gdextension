# Build the Windows x64 extension with MSVC.
# Works from any PowerShell (5.1 or 7): if cl.exe is not on PATH, the newest
# Visual Studio (2019, 2022, 18 or Build Tools) with the C++ x64 tools is
# located with vswhere and its x64 environment is imported.
param(
    [ValidateSet("dense", "flecs")][string]$Backend = "flecs"
)
$ErrorActionPreference = "Stop"

function Import-MsvcEnvironment {
    if (Get-Command cl.exe -ErrorAction SilentlyContinue) { return }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) {
        throw "cl.exe is not on PATH and vswhere.exe was not found. Install Visual Studio or the Build Tools with 'Desktop development with C++'."
    }
    $vs = & $vswhere -latest -prerelease -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath |
        Select-Object -First 1
    if (-not $vs) { throw "No Visual Studio installation with the C++ x64 tools was found." }
    $vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
    if (-not (Test-Path $vcvars)) { throw "Missing $vcvars" }
    Write-Host "Using MSVC from $vs"
    $lines = & cmd.exe /s /c "`"$vcvars`" >nul 2>&1 && set"
    foreach ($line in $lines) {
        if ($line -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
    }
    if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) { throw "vcvars64.bat did not put cl.exe on PATH" }
}

Push-Location $PSScriptRoot
try {
    Import-MsvcEnvironment
    $dest = "demo/addons/sim_ecs/bin"
    $dll = "$dest/sim_ecs.dll"
    New-Item -ItemType Directory -Force -Path $dest, "build" | Out-Null

    # Godot keeps the DLL open while the editor or a game is running.
    if (Test-Path $dll) {
        try { [System.IO.File]::Open((Resolve-Path $dll), "Open", "ReadWrite", "None").Dispose() }
        catch { throw "$dll is locked. Close the Godot editor and any running game, then rebuild." }
    }

    # /fp:strict keeps IEEE semantics and disables FMA contraction, the MSVC
    # equivalent of -fno-fast-math -ffp-contract=off (design section 10).
    $flags = @("/nologo", "/O2", "/fp:strict", "/MT", "/W3", "/Brepro")
    $extra = @()
    if ($Backend -eq "flecs") {
        $dir = "third_party/flecs/distr"
        if (-not (Test-Path "$dir/flecs.c")) { throw "Fetch Flecs v4.2.0 into third_party/flecs first" }
        & cl.exe @flags /std:c11 /c "$dir/flecs.c" /Fobuild/flecs.obj
        if ($LASTEXITCODE -ne 0) { throw "Flecs compilation failed" }
        $extra = @("/DSIM_FLECS", "/I$dir", "build/flecs.obj", "ws2_32.lib")
    }
    # The bridge, built-in kernels and any project kernels under systems/.
    $sources = @(Get-ChildItem src/*.cpp, systems/*.cpp -ErrorAction SilentlyContinue | Resolve-Path -Relative)
    & cl.exe @flags /EHsc /std:c++17 /Isrc /LD @sources /Fobuild\ @extra /link /Brepro "/OUT:$dll" /IMPLIB:build/sim_ecs.lib
    if ($LASTEXITCODE -ne 0) { throw "Extension build failed" }

    # Seed the extension list before the first editor scan (same as prepare.py).
    $null = New-Item -ItemType Directory -Force -Path "demo/.godot"
    $entry = "res://addons/sim_ecs/sim_ecs.gdextension"
    $cfg = "demo/.godot/extension_list.cfg"
    if (!(Test-Path $cfg) -or $entry -notin (Get-Content $cfg)) { Add-Content -Path $cfg -Value $entry -Encoding ascii }

    $id = (Get-FileHash $dll -Algorithm SHA256).Hash.Substring(0, 10).ToLowerInvariant()
    Set-Content -Path "demo/addons/sim_ecs/build.txt" -Value "$id/windows" -Encoding ascii
    Write-Host "Built windows ($Backend) $id"
} finally {
    Pop-Location
}
