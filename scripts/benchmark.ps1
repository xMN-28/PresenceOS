param(
    [ValidateRange(5,3600)][int]$Seconds = 60,
    [string]$Scenario = 'Unspecified',
    [string]$Output = 'presenceos-performance.csv'
)
$ErrorActionPreference = 'Stop'
$logicalProcessors = [Environment]::ProcessorCount
$clock = [Diagnostics.Stopwatch]::StartNew()
$previous = @{}
$rows = [Collections.Generic.List[object]]::new()
if (!(Get-Process -Name PresenceOS -ErrorAction SilentlyContinue)) {
    throw 'Start PresenceOS before taking process measurements.'
}
while ($clock.Elapsed.TotalSeconds -le $Seconds) {
    $elapsed = $clock.Elapsed.TotalSeconds
    foreach ($process in @(Get-Process -Name PresenceOS,PresenceOSSettings -ErrorAction SilentlyContinue)) {
        $pidKey = $process.Id
        if ($previous.ContainsKey($pidKey)) {
            $before = $previous[$pidKey]
            $cpu = ($process.CPU - $before.Cpu) * 100 / (($elapsed - $before.Time) * $logicalProcessors)
            $rows.Add([pscustomobject]@{
                Scenario = $Scenario; Process = $process.ProcessName; PID = $pidKey
                ElapsedSeconds = [Math]::Round($elapsed, 3); CPUPercent = [Math]::Round($cpu, 4)
                WorkingSetMiB = [Math]::Round($process.WorkingSet64 / 1MB, 2)
            })
        }
        $previous[$pidKey] = @{Cpu = $process.CPU; Time = $elapsed}
    }
    Start-Sleep -Milliseconds 1000
}
if (!$rows.Count) { throw 'No process measurements were collected.' }
$rows | Export-Csv -LiteralPath $Output -NoTypeInformation
$rows | Group-Object Process | ForEach-Object {
    $cpu = $_.Group | Measure-Object CPUPercent -Average -Maximum
    $ram = $_.Group | Measure-Object WorkingSetMiB -Average -Maximum
    [pscustomobject]@{
        Process = $_.Name; Samples = $_.Count; AverageCPU = [Math]::Round($cpu.Average, 4)
        PeakCPU = $cpu.Maximum; AverageMiB = [Math]::Round($ram.Average, 2); PeakMiB = $ram.Maximum
    }
}
