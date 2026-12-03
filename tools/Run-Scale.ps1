[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Executable,
    [Parameter(Mandatory)] [string] $Run,
    [string[]] $Cases = @('real', '50k', '500k'),
    [ValidateSet('model', 'graphics')] [string[]] $Modes = @('model', 'graphics'),
    [ValidateRange(30, 1200)] [int] $TimeoutSeconds = 480,
    [ValidateRange(1, 24)] [int] $ResidentLimitGiB = 12
)

$ErrorActionPreference = 'Stop'
if ($Run -notmatch '^[a-zA-Z0-9_-]+$') { throw 'The run label must be a simple directory name.' }
$project = (Get-Location).Path
$app = (Resolve-Path -LiteralPath $Executable).Path
$output = (New-Item -ItemType Directory -Path ".local/scale/runs/$Run").FullName
$environment = [ordered] @{
    cpu = (Get-CimInstance Win32_Processor | Select-Object -First 1 -ExpandProperty Name).Trim()
    logicalProcessors = [Environment]::ProcessorCount
    operatingSystem = (Get-CimInstance Win32_OperatingSystem).Caption
    totalRamBytes = (Get-CimInstance Win32_OperatingSystem).TotalVisibleMemorySize * 1KB
    executableSha256 = (Get-FileHash -LiteralPath $app).Hash.ToLowerInvariant()
    sourceCommit = (git rev-parse HEAD).Trim()
    timeoutSeconds = $TimeoutSeconds
    residentLimitGiB = $ResidentLimitGiB
}
$environment | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'environment.json') -Encoding utf8

foreach ($case in $Cases) {
    $catalog = (Resolve-Path -LiteralPath ".local/scale/data/$case").Path
    foreach ($mode in $Modes) {
        $name = "$case-$mode"
        $report = Join-Path $output $name
        $start = [Diagnostics.ProcessStartInfo]::new($app)
        $start.CreateNoWindow = $true
        $start.RedirectStandardOutput = $true
        $start.RedirectStandardError = $true
        $start.WorkingDirectory = $project
        $start.Environment['GALLIUM_DRIVER'] = 'llvmpipe'
        $start.Environment['LIBGL_ALWAYS_SOFTWARE'] = 'true'
        foreach ($argument in '--catalog', $catalog, "--scale-$mode", $report) {
            $start.ArgumentList.Add($argument)
        }
        $process = [Diagnostics.Process]::Start($start)
        try {
            $watch = [Diagnostics.Stopwatch]::StartNew()
            $stdout = $process.StandardOutput.ReadToEndAsync()
            $stderr = $process.StandardError.ReadToEndAsync()
            [long] $peak = 0
            $reason = $null
            while (-not $process.WaitForExit(1000)) {
                $process.Refresh()
                $peak = [Math]::Max($peak, $process.PeakWorkingSet64)
                if ($peak -gt $ResidentLimitGiB * 1GB) { $reason = 'resident-memory-limit'; break }
                if ($watch.Elapsed.TotalSeconds -gt $TimeoutSeconds) { $reason = 'time-limit'; break }
            }
            if ($reason -and -not $process.HasExited) {
                $process.Kill()
                $process.WaitForExit()
            }
            $stdout.Result | Set-Content -LiteralPath (Join-Path $output "$name.stdout.log") -Encoding utf8
            $stderr.Result | Set-Content -LiteralPath (Join-Path $output "$name.stderr.log") -Encoding utf8
            $runStatus = [ordered] @{
                case = $case; mode = $mode; exitCode = $process.ExitCode; limitReason = $reason
                elapsedSeconds = [Math]::Round($watch.Elapsed.TotalSeconds, 2); sampledPeakWorkingSetBytes = $peak
            }
            $runStatus | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output "$name.status.json") -Encoding utf8
            $runStatus | ConvertTo-Json -Compress
            if ($process.ExitCode) { Get-Content -LiteralPath (Join-Path $output "$name.stderr.log") -Tail 8 }
        } finally {
            if (-not $process.HasExited) {
                $process.Kill()
                $process.WaitForExit()
            }
            $process.Dispose()
        }
    }
}
