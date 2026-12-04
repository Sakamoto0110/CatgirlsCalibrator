[CmdletBinding()]
param(
    [string]$VawLauncher,
    [string]$MesaDirectory,
    [string]$SoftwareOutputDirectory,
    [switch]$Validate
)

$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path $PSScriptRoot -Parent
$baseline = Get-Content -LiteralPath (Join-Path $projectRoot 'config/baseline.json') -Raw | ConvertFrom-Json
$presetsPath = Join-Path $projectRoot 'CMakeUserPresets.json'
$workspacePreset = if (!$VawLauncher -and (Test-Path -LiteralPath $presetsPath -PathType Leaf)) {
    (Get-Content -LiteralPath $presetsPath -Raw | ConvertFrom-Json).configurePresets |
        Where-Object name -CEQ 'workspace-package' | Select-Object -First 1
}
if (!$workspacePreset) {
    if (-not $VawLauncher) {
        $VawLauncher = Join-Path (Split-Path $projectRoot -Parent) 'VAW/projects/Pixie/.governance/vaw.ps1'
    }
    $VawLauncher = (Resolve-Path -LiteralPath $VawLauncher).Path
    $live = & $VawLauncher -Action baseline -Arguments @{ Action = 'status' } | ConvertFrom-Json
    if ($LASTEXITCODE -or $live.status -ne 'active' -or $live.generation -ne $baseline.generation -or
        $live.snapshotId -cne $baseline.snapshotId) {
        throw 'The project pin differs from the active Pixie baseline. Reconcile config/baseline.json before building.'
    }
}

$vswhere = Join-Path (Get-Item 'Env:ProgramFiles(x86)').Value 'Microsoft Visual Studio/Installer/vswhere.exe'
$vsRoot = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsRoot) { throw 'Visual Studio 2026 with the required C++ tools was not found.' }
$cmakeBin = Join-Path $vsRoot 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin'
$cmake = Join-Path $cmakeBin 'cmake.exe'
$ctest = Join-Path $cmakeBin 'ctest.exe'
if (-not (Test-Path -LiteralPath $cmake -PathType Leaf)) { throw 'The Visual Studio CMake workload was not found.' }

Push-Location -LiteralPath $projectRoot
try {
    $output = Join-Path $projectRoot 'build'
    if ($workspacePreset) {
        $build = $workspacePreset.binaryDir.Replace('${sourceDir}', $projectRoot)
        & $cmake --preset $workspacePreset.name
        if ($LASTEXITCODE) { throw 'Local Pixie package configuration failed.' }
    } else {
        $workspaceDirectory = Join-Path $projectRoot '.vaw'
        $definitionFile = Join-Path $workspaceDirectory 'workspace.json'
        $null = New-Item -ItemType Directory -Force -Path @($workspaceDirectory, $output)
        if (-not (Test-Path -LiteralPath $definitionFile -PathType Leaf)) {
            $registration = @($live.workspaces | Where-Object { $_.root -eq $projectRoot })
            if ($registration.Count -eq 1) {
                $workspaceId = $registration[0].workspaceId
            } else {
                $rootHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData(
                    [Text.Encoding]::UTF8.GetBytes($projectRoot.ToLowerInvariant()))).ToLowerInvariant()
                $workspaceId = 'cat-girl-graph-explorer-' + $rootHash.Substring(0, 12)
            }
            @{
                schemaVersion = 1
                id = $workspaceId
                consumerId = 'sdk-consumer'
                root = $projectRoot
                purpose = 'current'
                snapshotId = $null
                dimensions = @{ configuration = $baseline.configuration; profile = $baseline.profile }
                outputRoots = @($output)
                projectionPath = '.vaw/selection.json'
            } | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $definitionFile -Encoding utf8
        }
        $definition = Get-Content -LiteralPath $definitionFile -Raw | ConvertFrom-Json
        $workspaceId = $definition.id
        & $VawLauncher -Action baseline -Arguments @{ Action = 'register'; WorkspacePath = $definitionFile }
        if ($LASTEXITCODE) { throw 'VAW refused the workspace registration.' }

        $operation = @{
            Action = 'invoke'
            WorkspaceId = $workspaceId
            Operation = 'configure-consumer'
            ExpectedGeneration = $baseline.generation
            ExpectedSnapshotId = $baseline.snapshotId
        }
        $build = Join-Path $output 'build'
        if (-not (Test-Path -LiteralPath (Join-Path $build 'CMakeCache.txt') -PathType Leaf) -or $Validate) {
            & $VawLauncher -Action baseline -Arguments $operation
            if ($LASTEXITCODE) { throw 'The governed Pixie consumer configuration failed.' }
        }
        if ($Validate) {
            $operation.Operation = 'test-consumer'
            & $VawLauncher -Action baseline -Arguments $operation
            if ($LASTEXITCODE) { throw 'The governed SDK identity probe failed.' }
        }
    }
    if ($Validate -and (!$workspacePreset -or !(Test-Path -LiteralPath (Join-Path $PSScriptRoot 'Build-Scene25.ps1')))) {
        $regenerated = Join-Path $output 'recreated-graph.json'
        & py -B tools/normalize.py --output $regenerated --evidence (Join-Path $output 'recreated-dataset-validation.json')
        if ($LASTEXITCODE -or (Get-FileHash -LiteralPath $regenerated).Hash -cne
                            (Get-FileHash -LiteralPath 'data/graph.json').Hash) {
            throw 'The committed dataset differs from a clean normalization.'
        }
    }

    if ($workspacePreset) {
        & $cmake --build --preset $workspacePreset.name --parallel 6
    } else {
        & $cmake --build $build --config $baseline.configuration --target CatGirlGraphExplorer explorer-model-tests authored-overlay-tests constraint-tests configuration-search-tests --parallel 6
    }
    if ($LASTEXITCODE) { throw 'The standalone build failed.' }
    $runnable = Join-Path $build 'explorer'
    if (-not $MesaDirectory) {
        $localMesa = Join-Path $projectRoot '.local/mesa'
        if (Test-Path -LiteralPath $localMesa -PathType Container) { $MesaDirectory = $localMesa }
    }
    if ($MesaDirectory) {
        $MesaDirectory = (Resolve-Path -LiteralPath $MesaDirectory).Path
        $mesa = Get-Content -LiteralPath 'config/mesa-rdp.json' -Raw | ConvertFrom-Json -AsHashtable
        foreach ($file in $mesa.files.Keys) {
            $actual = (Get-FileHash -LiteralPath (Join-Path $MesaDirectory $file) -Algorithm SHA256).Hash
            if ($actual.ToLowerInvariant() -cne $mesa.files[$file]) {
                throw "Mesa provider file differs from config/mesa-rdp.json: $file"
            }
        }
        $release = if ($SoftwareOutputDirectory) {
            $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($SoftwareOutputDirectory)
        } else {
            Join-Path $projectRoot 'out/Release-software'
        }
        $null = New-Item -ItemType Directory -Force -Path $release
        Copy-Item -Path (Join-Path $runnable '*') -Destination $release -Recurse -Force
        foreach ($file in $mesa.files.Keys) {
            Copy-Item -LiteralPath (Join-Path $MesaDirectory $file) -Destination $release -Force
        }
        $runnable = $release
    }
    if ($Validate) {
        & $ctest --test-dir $build -C $baseline.configuration --output-on-failure
        if ($LASTEXITCODE) { throw 'Model and layout validation failed.' }
        if ($workspacePreset) {
            & (Join-Path $build "$($baseline.configuration)/baseline-sdk-consumer.exe")
            if ($LASTEXITCODE) { throw 'Local SDK identity probe failed.' }
        }
        $exe = Join-Path $runnable 'CatGirlGraphExplorer.exe'
        $priorDriver = $env:GALLIUM_DRIVER
        $priorSoftware = $env:LIBGL_ALWAYS_SOFTWARE
        try {
            if ($MesaDirectory) {
                $env:GALLIUM_DRIVER = 'llvmpipe'
                $env:LIBGL_ALWAYS_SOFTWARE = 'true'
            }
            & $exe --smoke (Join-Path $output 'validation')
            if ($LASTEXITCODE) { throw 'Renderer or navigation validation failed.' }
        }
        finally {
            $env:GALLIUM_DRIVER = $priorDriver
            $env:LIBGL_ALWAYS_SOFTWARE = $priorSoftware
        }
    }
}
finally {
    Pop-Location
}
