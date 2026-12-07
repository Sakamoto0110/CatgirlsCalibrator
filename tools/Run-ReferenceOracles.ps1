[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string]$ExplorerBuild,
    [string]$SceneCli,
    [string]$ReferenceArchive,
    [string]$OutputDirectory
)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$build = (Resolve-Path -LiteralPath $ExplorerBuild).Path
if (!$ReferenceArchive) {
    # the nearest folder above the checkout that holds the shared SDKs, at any checkout depth
    $workspace = Split-Path $root -Parent
    while ($workspace -and -not (Test-Path -LiteralPath (Join-Path $workspace 'SDKs/CatgirlGraphEngine'))) {
        $workspace = Split-Path $workspace -Parent
    }
    if (!$workspace) { throw 'Run from an Explorer checkout inside the workspace or pass -ReferenceArchive.' }
    $ReferenceArchive = Join-Path $workspace 'Evidence/GraphEngine/Consolidation/Baseline/sources/studio.zip'
}
$archive = (Resolve-Path -LiteralPath $ReferenceArchive).Path
$expectedSnapshot = 'd0fbc8efd112bf73519539acac318256f3a9388e4a97f186342deffdbbdfcc3b'
if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant() -cne $expectedSnapshot) {
    throw 'Expected the frozen pre-consolidation Studio source archive.'
}
if (!$SceneCli) { $SceneCli = Join-Path $build 'Release/catgirl-scene25.exe' }
$cli = (Resolve-Path -LiteralPath $SceneCli).Path
$catalog = (Resolve-Path -LiteralPath (Join-Path $build 'scene25')).Path
$searchTests = (Resolve-Path -LiteralPath (Join-Path $build 'Release/configuration-search-tests.exe')).Path
if (!$OutputDirectory) {
    $OutputDirectory = Join-Path $root ('.local/reference-oracles/' + [guid]::NewGuid())
}
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
if (Test-Path -LiteralPath $output) { throw 'Choose a fresh oracle output directory.' }
$emptySource = Join-Path $output 'empty-nuget-source'
$null = New-Item -ItemType Directory -Path $emptySource -Force
$reference = Join-Path $output 'studio'
Expand-Archive -LiteralPath $archive -DestinationPath $reference
$artifacts = Join-Path $output 'artifacts'
$source = Join-Path $root 'data/source'
$fixture = Join-Path $root 'tests/fixtures/scene25'
$buildEnvironment = @{
    DOTNET_CLI_HOME = Join-Path $output 'dotnet-home'
    NUGET_PACKAGES = Join-Path $output 'packages'
    DOTNET_CLI_TELEMETRY_OPTOUT = '1'
    DOTNET_GENERATE_ASPNET_CERTIFICATE = 'false'
    DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE = 'true'
    DOTNET_NOLOGO = '1'
}
$previous = @{}
foreach ($name in $buildEnvironment.Keys) {
    $previous[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
    [Environment]::SetEnvironmentVariable($name, $buildEnvironment[$name], 'Process')
}
try {
    foreach ($name in @('ConstraintOracle', 'SceneContractOracle')) {
        $project = Join-Path $PSScriptRoot "$name/$name.csproj"
        dotnet build $project -c Release --source $emptySource --artifacts-path $artifacts "-p:ConsumerRoot=$reference"
        if ($LASTEXITCODE) { throw "Failed to build $name from the frozen Studio archive." }
    }
    $search = Join-Path $output 'search.json'
    & $searchTests (Join-Path $root 'data/graph.json') $search
    if ($LASTEXITCODE) { throw 'Explorer configuration-search replay failed.' }
    $constraintOracle = Join-Path $artifacts 'bin/ConstraintOracle/release/ConstraintOracle.dll'
    dotnet $constraintOracle $source $reference '03efc50f9bf8c3fcff25792d973a350a910c9126' $search |
        Set-Content -LiteralPath (Join-Path $output 'constraints.json') -Encoding utf8
    if ($LASTEXITCODE) { throw 'The frozen constraint oracle found a difference.' }

    $draft = Join-Path $fixture 'scene.json'
    $legacy = Join-Path $fixture 'legacy.json'
    $evaluation = Join-Path $output 'evaluate.json'
    $migration = Join-Path $output 'migrate.json'
    & $cli $catalog evaluate $draft | Set-Content -LiteralPath $evaluation -Encoding utf8
    if ($LASTEXITCODE) { throw 'Native scene evaluation failed.' }
    & $cli $catalog migrate $legacy (Join-Path $fixture 'migration-request.json') |
        Set-Content -LiteralPath $migration -Encoding utf8
    if ($LASTEXITCODE) { throw 'Native legacy migration failed.' }
    $sceneOracle = Join-Path $artifacts 'bin/SceneContractOracle/release/SceneContractOracle.dll'
    dotnet $sceneOracle $root $draft $evaluation $legacy $migration $cli $catalog |
        Set-Content -LiteralPath (Join-Path $output 'scene.json') -Encoding utf8
    if ($LASTEXITCODE) { throw 'The frozen scene oracle found a difference.' }
    Write-Output "Independent reference oracles passed. Reports are in $output"
} finally {
    foreach ($name in $previous.Keys) {
        [Environment]::SetEnvironmentVariable($name, $previous[$name], 'Process')
    }
}
