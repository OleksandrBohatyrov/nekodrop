# SPDX-License-Identifier: GPL-2.0-only
# Test-only recovery contract. Synthetic proof flags, no Windows actions.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$target = 'PCI\VEN_10EC&DEV_8852&SUBSYS_485217AA&REV_00'
$instance = "$target\SIM1"
$snapshot = @{Id=$instance; Hardware=$target; Inf='oem42.inf'; Package='fixture-A'
    Provider='Realtek'; Service='rtwlane6'; Version='6001.0.10.340'; Trusted=$true}
$proxy = @{Id=$instance; Hardware=$target; Service='WUDFRd'; Package='fixture-proxy'}
$peer = $proxy.Clone()
$peer.Id = "$target\SIM2"
$journal = @{Id=$instance; Phase='pending'; Idle=$true; Valid=$true; Reboot=$false}
$package = $snapshot.Clone()
$actions = [Collections.Generic.List[string]]::new()

function Test-Original($Record) {
    foreach ($key in $snapshot.Keys) {
        if (-not [object]::Equals($Record[$key], $snapshot[$key])) { return $false }
    }
    return $true
}

function Get-RecoveryState($Log, $Devices, $Packages) {
    if ($Log['Valid'] -isnot [bool] -or !$Log['Valid'] -or $Log['Id'] -cne $instance) { return 'blocked' }
    if ($Log['Reboot'] -isnot [bool] -or $Log['Reboot']) { return 'recheck' }
    if ($Log['Idle'] -isnot [bool] -or !$Log['Idle']) { return 'quarantine' }
    $byId = @($Devices | Where-Object { $_['Id'] -ceq $Log['Id'] })
    if ($byId.Count -ne 1) { return 'blocked' }
    $current = $byId[0]
    if ($current['Hardware'] -cne $target) { return 'blocked' }
    if ($Log['Phase'] -ceq 'verify') {
        if ((Test-Original $current) -and $current['Wlan'] -is [bool] -and $current['Wlan'] -and
            $current['Bluetooth'] -is [bool] -and $current['Bluetooth']) { return 'verified' }
        return 'blocked'
    }
    if ($Log['Phase'] -cne 'pending' -or $current['Service'] -cne $proxy.Service -or
        $current['Package'] -cne $proxy.Package) { return 'blocked' }
    $local = @($Packages | Where-Object { $_['Inf'] -ieq $snapshot.Inf })
    if ($local.Count -ne 1 -or !(Test-Original $local[0])) { return 'blocked' }
    $actions.Add("simulate:$($current['Id']):$($local[0].Inf)")
    return 'verify'
}

$script:count = 0
function Check($Expected, $Log, $Devices, $Packages) {
    $actions.Clear()
    $result = Get-RecoveryState $Log $Devices $Packages
    if ($result -cne $Expected) { throw "case $script:count expected $Expected got $result" }
    if ($Expected -eq 'verify') {
        if ($actions.Count -ne 1 -or $actions[0] -cne "simulate:$($instance):oem42.inf") { throw 'wrong action' }
    } elseif ($actions.Count) { throw 'unexpected action' }
    $script:count++
}

Check verify $journal @($proxy,$peer) @($package)
Check verify $journal @($peer,$proxy) @($package)
Check blocked $journal @($peer) @($package)
Check blocked $journal @($proxy,$proxy) @($package)
Check blocked $journal @($proxy) @()
Check blocked $journal @($proxy) @($package,$package)
$wrongLog = $journal.Clone()
$wrongLog.Id = $peer.Id
Check blocked $wrongLog @($proxy,$peer) @($package)
$interrupted = $journal.Clone()
$interrupted.Phase = 'interrupted'
Check blocked $interrupted @($proxy) @($package)
Check blocked $journal @($snapshot) @($package)
foreach ($key in $proxy.Keys) {
    $bad = $proxy.Clone()
    $bad[$key] = 'different'
    Check blocked $journal @($bad) @($package)
}
foreach ($key in $snapshot.Keys) {
    $bad = $package.Clone()
    $bad[$key] = 'different'
    Check blocked $journal @($proxy) @($bad)
}
Check quarantine @{Id=$instance; Valid=$true; Reboot=$false} @($proxy) @($package)
Check quarantine @{Id=$instance; Valid=$true; Reboot=$false; Idle='false'} @($proxy) @($package)
Check blocked @{} @($proxy) @($package)
Check recheck @{Id=$instance; Valid=$true; Reboot=$true} @($proxy) @($package)
$verify = $journal.Clone()
$verify.Phase = 'verify'
Check blocked $verify @($proxy) @($package)
$restored = $snapshot + @{Wlan=$true; Bluetooth=$true}
Check verified $verify @($restored) @()
foreach ($key in $restored.Keys) {
    $bad = $restored.Clone()
    $bad.Remove($key)
    Check blocked $verify @($bad) @()
}
"Recovery contract passed $script:count cases"
