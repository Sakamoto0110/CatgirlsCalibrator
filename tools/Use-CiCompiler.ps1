# Use the matching VS 2026 x64 tools in this job only. The Pixie authoring SDK
# verifies both the full compiler version and Windows SDK version during configure.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Destination,
    [string]$DownloadDirectory
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$kit = '10.0.26100.0'
$kits = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots').KitsRoot10
$kitBin = Join-Path $kits "bin/$kit/x64"
foreach ($file in "$kitBin/rc.exe","$kitBin/mt.exe","$kits/Include/$kit/um/Windows.h","$kits/Lib/$kit/ucrt/x64/ucrt.lib") {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Windows SDK $kit is required. Missing $file" }
}
if (!(Get-Command ninja.exe -ErrorAction SilentlyContinue)) {
    $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $env:PATH = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;$env:PATH"
}
$null = Get-Command ninja.exe -ErrorAction Stop
if (Test-Path -LiteralPath $Destination) { throw "Use an unused tool directory: $Destination" }
$toolset = [IO.Directory]::CreateDirectory($Destination).FullName
if (!$DownloadDirectory) { $DownloadDirectory = "$toolset/downloads" }
[void][IO.Directory]::CreateDirectory($DownloadDirectory)
$packages = Get-Content -LiteralPath "$PSScriptRoot/msvc-14.51.json" -Raw | ConvertFrom-Json
foreach ($package in $packages) {
    if ($package.file -cnotmatch '^[A-Za-z0-9.]+\.vsix$' -or $package.sha256 -cnotmatch '^[a-f0-9]{64}$' -or
        $package.url -cnotmatch '^https://download\.visualstudio\.microsoft\.com/download/pr/[a-f0-9-]+/[a-f0-9]{64}/[A-Za-z0-9.]+\.vsix$') {
        throw 'Invalid Visual Studio package identity.'
    }
    $file = Join-Path $DownloadDirectory $package.file
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) {
        Invoke-WebRequest -Uri $package.url -OutFile $file
    }
    if ((Get-FileHash -LiteralPath $file).Hash -ine $package.sha256) { throw "Unexpected VSIX digest for $($package.file)." }
    $archive = [IO.Compression.ZipFile]::OpenRead($file)
    try {
        $prefix = 'Contents/VC/Tools/MSVC/14.51.36231/'
        foreach ($entry in $archive.Entries) {
            if (!$entry.FullName.StartsWith($prefix, [StringComparison]::Ordinal) -or !$entry.Name) { continue }
            $relative = [Uri]::UnescapeDataString($entry.FullName.Substring($prefix.Length))
            $path = [IO.Path]::GetFullPath($relative, $toolset)
            if (!$path.StartsWith("$toolset\", [StringComparison]::OrdinalIgnoreCase)) { throw 'Unexpected VSIX entry.' }
            [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $path)
        }
    } finally { $archive.Dispose() }
}
$bin = "$toolset\bin\Hostx64\x64"
$compiler = (Get-Item -LiteralPath "$bin\cl.exe").VersionInfo.FileVersion
if ($compiler -cne '19.51.36260.0') { throw "Unexpected compiler $compiler." }
$env:PATH = "$bin;$kitBin;$env:PATH"
$env:INCLUDE = "$toolset\include;$kits\Include\$kit\ucrt;$kits\Include\$kit\shared;$kits\Include\$kit\um;$kits\Include\$kit\winrt"
$env:LIB = "$toolset\lib\x64;$kits\Lib\$kit\ucrt\x64;$kits\Lib\$kit\um\x64"
$env:WindowsSDKVersion = "$kit\"
$env:CC = "$bin\cl.exe"
$env:CXX = $env:CC
Write-Host "Using MSVC $compiler and Windows SDK $kit."
