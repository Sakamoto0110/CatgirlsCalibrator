[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$EngineSdk,
    [Parameter(Mandatory)][string]$PixieSdk,
    [Parameter(Mandatory)][string]$SceneCli,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$Cmake = 'cmake',
    [string]$Ctest = 'ctest',
    [string]$MesaDirectory,
    [switch]$UseNinja
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$root = Split-Path -Parent $PSScriptRoot
$engineRoot = (Resolve-Path -LiteralPath $EngineSdk).Path
$pixieRoot = (Resolve-Path -LiteralPath $PixieSdk).Path
$cli = (Resolve-Path -LiteralPath $SceneCli).Path
$build = Join-Path $OutputDirectory 'build'
$package = Join-Path $OutputDirectory 'package'
$baseline = Get-Content -LiteralPath (Join-Path $root 'config/baseline.json') -Raw | ConvertFrom-Json
$engine = Get-Content -LiteralPath (Join-Path $engineRoot 'manifest.json') -Raw | ConvertFrom-Json
$cliInputs = Get-Content -LiteralPath (Join-Path (Split-Path (Split-Path $cli)) 'deployment-inputs.json') -Raw | ConvertFrom-Json
if ($cliInputs.sdkId -cne $engine.sdkId -or
    (Get-FileHash -LiteralPath (Join-Path (Split-Path $cli) (Split-Path -Leaf $engine.runtime))).Hash -ne $engine.files.($engine.runtime)) {
    throw 'The CLI package uses a different CatgirlEngine SDK.'
}

$generator = if ($UseNinja) { @('-G', 'Ninja Multi-Config') } else { @('-A', 'x64') }
& $Cmake -S $root -B $build @generator -DCMAKE_CONFIGURATION_TYPES=Release -DPIXIE_ENGINE_MODE=PACKAGE "-DPIXIE_SDK_ROOT=$pixieRoot" `
    "-DPIXIE_SDK_PROFILE=$($baseline.profile)" "-DCATGIRL_ENGINE_SDK_ROOT=$engineRoot" `
    "-DCATGIRL_CALIBRATOR_ENGINE_SDK_VERSION=$($engine.version)" "-DCATGIRL_SCENE_CLI=$cli"
& $Cmake --build $build --config Release --parallel 6
& $Ctest --test-dir $build -C Release --output-on-failure --no-tests=error

$pixieIdentity = & (Join-Path $build 'Release/baseline-sdk-consumer.exe') | ConvertFrom-Json
if ($pixieIdentity.headerSdkId -cne $baseline.sdkId -or
    $pixieIdentity.sdk.sdkId -cne $baseline.sdkId -or $pixieIdentity.entityLifecycle -cne 'passed') {
    throw 'The loaded Pixie package differs from the Calibrator pin.'
}
$identity = & (Join-Path $build 'explorer/CatgirlsCalibrator.exe') --identity | ConvertFrom-Json
if ($identity.catgirlEngine.sdkId -cne $engine.sdkId) {
    throw 'The loaded CatgirlEngine differs from the qualified SDK.'
}
$sceneManifest = Get-Content -LiteralPath (Join-Path $build 'scene25/manifest.json') -Raw | ConvertFrom-Json
if ($sceneManifest.catalogRef -cne $cliInputs.catalogRef -or $sceneManifest.graphSha256 -cne $cliInputs.catalogGraphSha256) {
    throw 'The Calibrator generated catalog differs from the qualified CLI catalog.'
}
Copy-Item -LiteralPath (Join-Path $build 'explorer') -Destination $package -Recurse
$packageCli = Join-Path $package 'tools/catgirl-scene25.exe'
$null = [IO.Directory]::CreateDirectory((Split-Path $packageCli))
Copy-Item -LiteralPath $cli -Destination $packageCli
Copy-Item -LiteralPath (Join-Path $engineRoot $engine.runtime) -Destination (Split-Path $packageCli)

if ($MesaDirectory) {
    $mesa = Get-Content -LiteralPath (Join-Path $root 'config/mesa-rdp.json') -Raw | ConvertFrom-Json -AsHashtable
    foreach ($file in $mesa.files.Keys) {
        $source = Join-Path $MesaDirectory $file
        if ((Get-FileHash -LiteralPath $source).Hash -ne $mesa.files[$file]) {
            throw "The Mesa file differs from its pin at '$source'."
        }
        Copy-Item -LiteralPath $source -Destination $package
    }
    $priorDriver = $env:GALLIUM_DRIVER
    $priorSoftware = $env:LIBGL_ALWAYS_SOFTWARE
    try {
        $env:GALLIUM_DRIVER = 'llvmpipe'
        $env:LIBGL_ALWAYS_SOFTWARE = '1'
        & (Join-Path $package 'CatgirlsCalibrator.exe') --smoke (Join-Path $OutputDirectory 'graphics')
    } finally {
        $env:GALLIUM_DRIVER = $priorDriver
        $env:LIBGL_ALWAYS_SOFTWARE = $priorSoftware
    }
}
@{
    catgirl = $identity
    pixie = $pixieIdentity
    cliSha256 = (Get-FileHash -LiteralPath $packageCli).Hash.ToLowerInvariant()
    catalogRef = $sceneManifest.catalogRef
    catalogGraphSha256 = $sceneManifest.graphSha256
} | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'compatibility.json')
