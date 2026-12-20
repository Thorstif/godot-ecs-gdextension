# Run in a VS 2022 x64 Developer PowerShell with C++ desktop tools.
param([ValidateSet("dense", "flecs")][string]$Backend = "flecs")
$ErrorActionPreference = "Stop"
Push-Location $PSScriptRoot
try {
    $null = Get-Command cl.exe
    $dest = "demo/addons/sim_ecs/bin"
    New-Item -ItemType Directory -Force -Path $dest, "build" | Out-Null
    $extra = @()
    if ($Backend -eq "flecs") {
        $dir = "third_party/flecs/distr"
        if (-not (Test-Path "$dir/flecs.c")) { throw "Fetch Flecs v4.2.0 into third_party/flecs first" }
        & cl.exe /nologo /O2 /fp:strict /MT /std:c11 /c "$dir/flecs.c" /Fobuild/flecs.obj
        if ($LASTEXITCODE -ne 0) { throw "Flecs compilation failed" }
        $extra = @("/DSIM_FLECS", "/I$dir", "build/flecs.obj", "ws2_32.lib")
    }
    & cl.exe /nologo /O2 /fp:strict /MT /EHsc /std:c++17 /LD src/extension.cpp /Fobuild/extension.obj @extra /link "/OUT:$dest/sim_ecs.dll" /IMPLIB:build/sim_ecs.lib
    if ($LASTEXITCODE -ne 0) { throw "Extension build failed" }
    $null = New-Item -ItemType Directory -Force -Path "demo/.godot"
    $entry = "res://addons/sim_ecs/sim_ecs.gdextension"
    $cfg = "demo/.godot/extension_list.cfg"
    if (!(Test-Path $cfg) -or $entry -notin (Get-Content $cfg)) { Add-Content -Path $cfg -Value $entry -Encoding ascii }
    $id = (Get-FileHash "$dest/sim_ecs.dll").Hash.Substring(0,10)
    Set-Content -Path "demo/addons/sim_ecs/build.txt" -Value "$id/windows" -Encoding ascii
} finally {
    Pop-Location
}
