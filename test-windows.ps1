# Windows equivalent of test.sh: build, native core tests, then the Godot suite,
# demo smoke run and benchmark against the freshly built DLL.
# Godot: -Godot path, else $env:GODOT, else godot.exe on PATH. Close the editor first.
param(
    [string]$Godot = $env:GODOT,
    [int]$TimeoutSeconds = 180,
    [string]$Systems = $env:SIM_ECS_SYSTEMS
)
$ErrorActionPreference = "Stop"
Push-Location $PSScriptRoot
try {
    & "$PSScriptRoot\build-windows.ps1" -Systems $Systems   # also imports MSVC into this process

    # Native core checks. Never pass /DNDEBUG: the asserts carry side effects.
    $kernels = @(Get-ChildItem src/builtin_systems.cpp, systems/*.cpp -ErrorAction SilentlyContinue | Resolve-Path -Relative)
    if ($Systems) { $kernels += @(Get-ChildItem (Join-Path $Systems "*.cpp") | ForEach-Object { $_.FullName }) }
    & cl.exe /nologo /O2 /fp:strict /MT /W3 /EHsc /std:c++17 /Isrc tests/core.cpp @kernels /Fobuild\ /Febuild/core.exe
    if ($LASTEXITCODE -ne 0) { throw "Native test build failed" }
    & .\build\core.exe
    if ($LASTEXITCODE -ne 0) { throw "Native core tests failed" }

    if (-not $Godot) {
        $cmd = Get-Command godot.exe, godot -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($cmd) { $Godot = $cmd.Source }
    }
    if (-not $Godot -or -not (Test-Path $Godot)) { throw "Set -Godot or `$env:GODOT to the Godot 4.7.2 executable" }
    Write-Host "Godot: $Godot"

    # The GUI build detaches from the console, so run it with redirected output and wait.
    function Invoke-Godot([string]$Name, [string[]]$GodotArgs) {
        $log = "build/$Name.log"
        $err = "build/$Name.err.log"
        $p = Start-Process -FilePath $Godot -ArgumentList (@("--headless", "--path", "demo") + $GodotArgs) `
            -NoNewWindow -PassThru -RedirectStandardOutput $log -RedirectStandardError $err
        $null = $p.Handle  # cache the handle so ExitCode is available (PowerShell 5.1)
        if (-not $p.WaitForExit($TimeoutSeconds * 1000)) {
            $p.Kill()
            throw "$Name timed out after $TimeoutSeconds s"
        }
        $text = @(Get-Content $log) + @(Get-Content $err)
        $text | ForEach-Object { Write-Host $_ }
        Set-Content -Path $log -Value $text -Encoding utf8
        Remove-Item $err
        if ($text -match '^(SCRIPT ERROR|ERROR:|FAIL )') { throw "$Name reported errors (see $log)" }
        if ($p.ExitCode -ne 0) { throw "$Name exited with code $($p.ExitCode)" }
        return $text
    }
    function Assert-Line([string[]]$Text, [string]$Pattern, [string]$What) {
        if (-not ($Text -match $Pattern)) { throw "Missing expected output: $What" }
    }

    $null = Invoke-Godot "import" @("--import")
    $check = Invoke-Godot "kernels" @("--script", "kernels_check.gd")
    Assert-Line $check '^KERNELS OK' "KERNELS OK"
    $project = Invoke-Godot "project" @("--script", "project_kernel_test.gd")
    if ($Systems) { Assert-Line $project '^PROJECT KERNEL OK' "PROJECT KERNEL OK" }
    $suite = Invoke-Godot "suite" @("--script", "test.gd")
    Assert-Line $suite '^RESULT .* checks, 0 failures' "RESULT ... 0 failures"
    $demo = Invoke-Godot "demo" @("--", "--smoke")
    Assert-Line $demo '^DEMO OK' "DEMO OK"
    $perf = Invoke-Godot "perf" @("--script", "benchmark.gd")
    Assert-Line $perf 'script 10k' "benchmark output"
    Write-Host "Windows: all checks passed"
} finally {
    Pop-Location
}
