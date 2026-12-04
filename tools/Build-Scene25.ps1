[CmdletBinding()]
param(
    [string]$SdkRoot,
    [string]$MesaDirectory,
    [switch]$Validate
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$build = Join-Path $root 'build/experimental'
if (!$SdkRoot -and (Test-Path -LiteralPath (Join-Path $root 'CMakeUserPresets.json') -PathType Leaf)) {
    & (Join-Path $PSScriptRoot 'Build.ps1') -MesaDirectory $MesaDirectory -Validate:$Validate
    return
}
if (!$SdkRoot) { throw 'Pass -SdkRoot or configure the Catgirls Workspace CMake preset.' }
$SdkRoot = (Resolve-Path -LiteralPath $SdkRoot).Path
$pin = Get-Content -LiteralPath (Join-Path $root 'config/baseline.json') -Raw | ConvertFrom-Json
$vswhere = Join-Path (Get-Item 'Env:ProgramFiles(x86)').Value 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'No Visual Studio C++ installation was found.' }
$bin = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin'
$cmake = Join-Path $bin cmake.exe
$configure = @('-S', $root, '-B', $build, '-G', 'Visual Studio 18 2026', '-A', 'x64', '-T', 'host=x64',
    '-DPIXIE_ENGINE_MODE=PACKAGE', "-DPIXIE_SDK_ROOT=$SdkRoot", "-DPIXIE_SDK_PROFILE=$($pin.profile)",
    "-DCMAKE_BUILD_TYPE=$($pin.configuration)", "-DCMAKE_CONFIGURATION_TYPES=$($pin.configuration)")
& $cmake @configure
if ($LASTEXITCODE) { throw 'Experimental configuration failed.' }
& $cmake --build $build --config $pin.configuration --parallel 6
if ($LASTEXITCODE) { throw 'Experimental build failed.' }
if ($MesaDirectory) {
    $mesa = Get-Content -LiteralPath (Join-Path $root 'config/mesa-rdp.json') -Raw | ConvertFrom-Json -AsHashtable
    foreach ($file in $mesa.files.Keys) {
        $source = Join-Path $MesaDirectory $file
        if ((Get-FileHash -LiteralPath $source).Hash.ToLowerInvariant() -cne $mesa.files[$file]) {
            throw "Invalid Mesa provider file $file."
        }
        Copy-Item -LiteralPath $source -Destination (Join-Path $build 'explorer')
    }
}
if ($Validate) {
    & (Join-Path $bin ctest.exe) --test-dir $build -C $pin.configuration --output-on-failure
    if ($LASTEXITCODE) { throw 'Experimental validation failed.' }
}
