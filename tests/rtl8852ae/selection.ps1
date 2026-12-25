# SPDX-License-Identifier: GPL-2.0-only
using namespace System.Management.Automation.Language
$ErrorActionPreference = 'Stop'
$script:SelfTest = $false
Set-StrictMode -Version Latest

# Extract reviewed declarations only. Never invoke either script entry point.
function Get-Definitions($File, $Variables, $Functions) {
    $errors = $null
    $ast = [Parser]::ParseFile((Join-Path $PSScriptRoot "../../installer/$File"), [ref]$null, [ref]$errors)
    if ($errors) { throw $errors[0] }
    $selected = @($ast.EndBlock.Statements | Where-Object {
        ($_ -is [AssignmentStatementAst] -and $_.Left -is [VariableExpressionAst] -and
            $_.Left.VariablePath.UserPath -in $Variables) -or
        ($_ -is [FunctionDefinitionAst] -and $_.Name -in $Functions)
    })
    if ($selected.Count -ne ($Variables.Count + $Functions.Count)) { throw "Review declarations in $File" }
    [scriptblock]::Create(($selected.Extent.Text -join [Environment]::NewLine))
}
. (Get-Definitions install.ps1 @('SupportedIntelIds','SupportedCardPattern') @(
    'Test-SupportedWifiCard','Test-NonWifiRtl8821Function','Test-UnportedCnviRadio','Test-UnportedBe211'))
. (Get-Definitions restore.ps1 @('SupportedIntelIds','KnownCatalogIds','KnownUsbCatalogIds',
    'ProxyServices','ProxyProvider','ProxyInfNames','VendorProfiles') @(
    'Resolve-RestoreTargetDevice','Get-PciVendorDevice','Get-UsbVendorDevice','Test-DeviceBoundToNekodrop',
    'Get-NekodropPublishedInfs','Test-NekodropInfContent','Test-TrustedInfPath','Select-VendorInfPackage',
    'Parse-DriverVersion','Get-VendorProfile','Get-BusVendorDevice','Assert-UniqueRestoreInstance',
    'Assert-RestoreResult','ConvertFrom-InfText','Test-RestoreInf'))

$cases = @(Import-Csv "$PSScriptRoot/devices.tsv" -Delimiter ([char]9) -Header Name,Id,Expected)
if ($cases.Count -ne 11) { throw 'incomplete fixtures' }
foreach ($case in $cases) {
    $device = @{InstanceId=$case.Id; FriendlyName='Fixture'; DriverInfPath='oem42.inf'
                DriverProvider='Realtek'; Service='rtwlane6'}
    $expected = $case.Expected -ne 'deny'
    if ((Test-SupportedWifiCard $device) -ne $expected) { throw "installer $($case.Name)" }
    if (($null -ne (Resolve-RestoreTargetDevice @($device))) -ne $expected) {
        throw "restore catalog $($case.Name)"
    }
}
'Installer and native recovery catalog passed 11 fixtures'
$inf = Get-Content "$PSScriptRoot/../../driver/regproxy/winawdl_regproxy.inf" -Raw
$manifest = Get-Content "$PSScriptRoot/../../rtw89radio/radio.json" -Raw | ConvertFrom-Json
foreach ($id in '8852','A85A','8922') {
    $advertised = @($manifest.adapters | Where-Object { $_.vendorId -eq '10EC' -and $_.deviceId -eq $id })
    if (($advertised.Count -gt 0) -ne ($id -eq '8922')) { throw "manifest $id" }
    if (($inf -match "PCI\\VEN_10EC&DEV_$id(?![0-9A-F])") -ne ($id -eq '8922')) { throw "INF $id" }
}
$one = @{InstanceId=$cases[0].Id; Service='WUDFRd'; DriverInfPath='oem99.inf'; DriverProvider='winairdrop project'}
$two = $one.Clone()
$two.InstanceId = $one.InstanceId.Replace('SIM1','SIM2')
function Expect-Stop([scriptblock]$Call, [string]$Message) {
    try { & $Call } catch {
        if ($_.Exception.Message -like "$Message*") { return }
        throw
    }
    throw "expected stop: $Message"
}
Expect-Stop { Resolve-RestoreTargetDevice @($one,$two) } 'Multiple proxy'
Expect-Stop { Resolve-RestoreTargetDevice @($two,$one) } 'Multiple proxy'
Expect-Stop { Resolve-RestoreTargetDevice @($one) } 'Unsupported RTL8852AE'
$held = $one.Clone()
$held.InstanceId = 'PCI\VEN_10EC&DEV_B852&SUBSYS_11223344&REV_00\SIM1'
$peer = $held.Clone()
$peer.InstanceId = $held.InstanceId.Replace('SIM1','SIM2')
$peer.Service = 'rtwlane6'
if ((Resolve-RestoreTargetDevice @($held)) -ne $held) { throw 'supported proxy' }
Expect-Stop { Resolve-RestoreTargetDevice @($held,$peer) } 'Restore target'
Expect-Stop { Assert-UniqueRestoreInstance @($peer) $held.InstanceId } 'Restore target'
Expect-Stop { Assert-UniqueRestoreInstance @() $held.InstanceId } 'Restore target'
Assert-UniqueRestoreInstance @($held) $held.InstanceId

$root = 'X:\SimulatedWindows'
$hardware = 'PCI\VEN_10EC&DEV_B852'
$good = @"
[Version]
Class=Net
Provider=Realtek
[Models]
%Device%=Install,$hardware
"@
function Find-FixtureInf($Recorded, $Store, $Content, $Id=$hardware) {
    $mock = @{Windir=$root; VendorId='10EC'; HardwareId=$Id
        PathExists={ param($p) $p -in "$root\INF\oem42.inf","$root\INF\oem55.inf" }
        ReadInfText={ param($p) $Content }}
    Select-VendorInfPackage -RecordedInfCandidates $Recorded -StoreDrivers $Store @mock
}
$path = "$root\INF\oem42.inf"
if ((Find-FixtureInf 'oem42.inf' @() $good) -ne $path) { throw 'recorded package' }
if (Find-FixtureInf 'oem42.inf' @() $good '') { throw 'missing target accepted' }
foreach ($wrong in '8852','A85A') {
    $id = $hardware.Replace('B852',$wrong)
    if (Find-FixtureInf 'oem42.inf' @() ($good.Replace($hardware,$id)) $id) { throw 'AE package' }
}
foreach ($invalid in @('winawdl_regproxy', '', $good.Replace('Net','Display'),
    $good.Replace('Realtek','Other'), $good.Replace('B852','8852'), $good.Replace('B852','B852F'),
    $good.Replace('%Device%', ';%Device%'), $good.Replace('[Models]','[Strings]'),
    $good.Replace('B852','B852&SUBSYS_99887766'))) {
    if (Find-FixtureInf 'oem42.inf' @() $invalid) { throw "bad recorded package: $invalid" }
}
if (Find-FixtureInf '..\oem42.inf' @() $good) { throw 'traversal' }
$other = [pscustomobject]@{ClassName='Net'; OriginalName='other.inf'; DriverName='oem55.inf'
    ProviderName='Realtek'; DriverVersion='7000.0.0.1'}
$second = [pscustomobject]@{ClassName='Net'; DriverName='oem42.inf'; OriginalName='native.inf'}
if (Find-FixtureInf @() @($other) '') { throw 'missing hardware evidence' }
if (Find-FixtureInf @() @($other,$second) $good) { throw 'ambiguous fallback' }
if (Find-FixtureInf @('oem42.inf','oem55.inf') @() $good) { throw 'conflicting records' }
if (Find-FixtureInf 'oem88.inf' @($other) $good) { throw 'missing recorded package' }
if ((Find-FixtureInf @() @($other) $good) -ne "$root\INF\oem55.inf") { throw 'unique fallback' }

$ok = @{Bound=$true; Reboot=$false}
$now = @{InstanceId=$held.InstanceId; Status='OK'; Service='rtwlane6'; DriverInfPath='oem42.inf'}
Assert-RestoreResult $ok $now $held.InstanceId $path
foreach ($bad in @($null, @{Bound=$true; Reboot=$true}, @{Bound=$false; Reboot=$false})) {
    Expect-Stop { Assert-RestoreResult $bad $now $held.InstanceId $path } 'Binding failed'
}
foreach ($field in $now.Keys) {
    $bad = $now.Clone()
    $bad[$field] = ''
    Expect-Stop { Assert-RestoreResult $ok $bad $held.InstanceId $path } 'Vendor binding'
}
$stillProxy = $now.Clone()
$stillProxy.Service = 'WUDFRd'
Expect-Stop { Assert-RestoreResult $ok $stillProxy $held.InstanceId $path } 'Vendor binding'
Expect-Stop { Assert-RestoreResult $ok $now $peer.InstanceId $path } 'Vendor binding'
Expect-Stop { Assert-RestoreResult $ok $now $held.InstanceId 'oem55.inf' } 'Vendor binding'
'INF fixture checks complete'

# Inspect production cleanup without executing it or resolving any PnP commands.
$restore = [Parser]::ParseFile((Join-Path $PSScriptRoot '../../installer/restore.ps1'), [ref]$null, [ref]$null)
$pnp = @($restore.FindAll({
    param($node)
    $node -is [CommandAst] -and $node.GetCommandName() -eq 'pnputil'
}, $true))
$deletes = @($pnp | Where-Object { $_.Extent.Text -match '/delete-driver' })
if ($deletes.Count -ne 1 -or $deletes[0].Extent.Text -ne 'pnputil /delete-driver $package.DriverName' -or
    @($pnp | Where-Object { $_.Extent.Text -match '/(force|uninstall|remove-device|scan-devices)\b' }).Count) {
    throw 'unexpected destructive cleanup command'
}
'Cleanup command policy passed'
