# Build the Windows x64 extension with MSVC.
# Works from any PowerShell (5.1 or 7): if cl.exe is not on PATH, the newest
# Visual Studio (2019, 2022, 18 or Build Tools) with the C++ x64 tools is
# located with vswhere and its x64 environment is imported.
# -Systems (or $env:SIM_ECS_SYSTEMS) adds a game's own kernel folder; see
# examples/project_kernel/README.md.
param([string]$Systems = $env:SIM_ECS_SYSTEMS)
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
    New-Item -ItemType Directory -Force -Path $dest, "build", "build/list" | Out-Null

    # Godot keeps the DLL open while the editor or a game is running.
    if (Test-Path $dll) {
        try { [System.IO.File]::Open((Resolve-Path $dll), "Open", "ReadWrite", "None").Dispose() }
        catch { throw "$dll is locked. Close the Godot editor and any running game, then rebuild." }
    }

    # /fp:strict keeps IEEE semantics and disables FMA contraction, the MSVC
    # equivalent of -fno-fast-math -ffp-contract=off (design section 10).
    $flags = @("/nologo", "/O2", "/fp:strict", "/MT", "/W3", "/Brepro")
    # The bridge, built-in kernels, kernels under systems/ and the -Systems folder.
    $sources = @(Get-ChildItem src/*.cpp, systems/*.cpp -ErrorAction SilentlyContinue | Resolve-Path -Relative)
    $kernels = @(Get-ChildItem src/builtin_systems.cpp, systems/*.cpp -ErrorAction SilentlyContinue | Resolve-Path -Relative)
    if ($Systems) {
        if (-not (Test-Path $Systems -PathType Container)) { throw "-Systems is not a folder: $Systems" }
        $project = @(Get-ChildItem (Join-Path $Systems "*.cpp") | ForEach-Object { $_.FullName })
        $sources += $project
        $kernels += $project
    }
    & cl.exe @flags /EHsc /std:c++17 /Isrc /LD @sources /Fobuild\ /link /Brepro "/OUT:$dll" /IMPLIB:build/sim_ecs.lib
    if ($LASTEXITCODE -ne 0) { throw "Extension build failed" }

    # List the registered kernels; a failed registration (such as a duplicate
    # name) stops the build. The names go into this target's manifest.
    & cl.exe /nologo /O1 /MT /EHsc /std:c++17 /Isrc tests/list_kernels.cpp @kernels /Fobuild\list\ /Febuild/list_kernels.exe | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "Kernel lister build failed" }
    & .\build\list_kernels.exe | Set-Content -Path build/kernels-windows.txt -Encoding ascii
    if ($LASTEXITCODE -ne 0) { throw "Native kernel registration failed (see the messages above)" }

    # Seed the extension list before the first editor scan (same as prepare.py).
    $null = New-Item -ItemType Directory -Force -Path "demo/.godot"
    $entry = "res://addons/sim_ecs/sim_ecs.gdextension"
    $cfg = "demo/.godot/extension_list.cfg"
    if (!(Test-Path $cfg) -or $entry -notin (Get-Content $cfg)) { Add-Content -Path $cfg -Value $entry -Encoding ascii }

    $id = (Get-FileHash $dll -Algorithm SHA256).Hash.Substring(0, 10).ToLowerInvariant()
    Set-Content -Path "demo/addons/sim_ecs/build.txt" -Value "$id/windows" -Encoding ascii
    $compiler = (& cmd.exe /c "cl.exe 2>&1" | Select-Object -First 1).ToString().Trim()
    $python = if (Get-Command python -ErrorAction SilentlyContinue) { "python" } else { "py" }
    & $python manifest.py windows $dll build/kernels-windows.txt $compiler $Systems
    if ($LASTEXITCODE -ne 0) { throw "Manifest failed" }
    Write-Host "Built windows $id"
} finally {
    Pop-Location
}
