# Smoke test for the Windows thumbnail provider build.
#
# Checks that the shell extension and the CLI were produced, that the DLL
# exports its COM entry points, and that the CLI rejects an empty invocation
# with the documented usage error instead of crashing.
$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$release = Join-Path $root "build/Release"
$dll = Join-Path $release "AnieThumbnail.dll"
$cli = Join-Path $release "anie_thumb_cli.exe"

foreach ($path in @($dll, $cli)) {
    if (-not (Test-Path -LiteralPath $path)) {
        throw "Missing build output: $path"
    }
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio/Installer/vswhere.exe"
if (-not (Test-Path -LiteralPath $vswhere)) {
    throw "vswhere.exe not found; cannot locate dumpbin"
}
$vsPath = & $vswhere -latest -products * `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -property installationPath
if (-not $vsPath) {
    throw "Visual Studio with C++ tools not found"
}
$dumpbin = Get-ChildItem -Path (Join-Path $vsPath "VC/Tools/MSVC") -Recurse -Filter dumpbin.exe |
    Where-Object { $_.FullName -like "*Hostx64\x64\dumpbin.exe" } |
    Select-Object -First 1
if (-not $dumpbin) {
    throw "dumpbin.exe not found"
}

$exports = & $dumpbin.FullName /nologo /exports $dll
foreach ($symbol in @("DllGetClassObject", "DllCanUnloadNow", "DllRegisterServer", "DllUnregisterServer")) {
    if (-not ($exports -match [regex]::Escape($symbol))) {
        throw "AnieThumbnail.dll does not export $symbol"
    }
}

$previous = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $cli 2>&1 | Out-Null
$code = $LASTEXITCODE
$ErrorActionPreference = $previous
if ($code -ne 2) {
    throw "anie_thumb_cli.exe without arguments should exit with code 2, got $code"
}

Write-Host "Smoke test passed."
