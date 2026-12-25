# SPDX-License-Identifier: GPL-2.0-only
using namespace System.Management.Automation.Language
$ErrorActionPreference = 'Stop'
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
    'Parse-DriverVersion','Get-VendorProfile'))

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
if ((Resolve-RestoreTargetDevice @($one,$two)) -eq $one -and
    (Resolve-RestoreTargetDevice @($two,$one)) -eq $two) {
    '::warning::K7 Recovery target depends on enumeration order. Hardware blocked.'
}

$root = 'X:\SimulatedWindows'
$hardware = $one.InstanceId.Split('\')[0..1] -join '\'
function Find-FixtureInf($Recorded, $Store, $Content) {
    $mock = @{Windir=$root; VendorId='10EC'; HardwareId=$hardware
        PathExists={ param($p) $p -eq "$root\INF\oem42.inf" }; ReadInfText={ param($p) $Content }}
    Select-VendorInfPackage -RecordedInfCandidates $Recorded -StoreDrivers $Store @mock
}
if ((Find-FixtureInf 'oem42.inf' @() $hardware) -ne "$root\INF\oem42.inf") { throw 'recorded package' }
if (Find-FixtureInf 'oem42.inf' @() 'winawdl_regproxy') { throw 'proxy package' }
if (Find-FixtureInf '..\oem42.inf' @() $hardware) { throw 'traversal' }
if (Find-FixtureInf 'oem42.inf' @() 'PCI\VEN_10EC&DEV_B852') {
    '::warning::K7 Recorded INF accepted with different hardware. Hardware blocked.'
}
$other = [pscustomobject]@{ClassName='Net'; OriginalName='other.inf'; DriverName='oem55.inf'
    ProviderName='Realtek'; DriverVersion='7000.0.0.1'; InfText='PCI\VEN_10EC&DEV_B852'}
if (Find-FixtureInf @() @($other) '') { throw 'other device in store' }
$other.PSObject.Properties.Remove('InfText')
if (Find-FixtureInf @() @($other) '') {
    '::warning::K7 Vendor fallback without hardware evidence. Hardware blocked.'
}
'INF fixture checks complete'
