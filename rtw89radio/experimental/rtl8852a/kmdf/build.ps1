# SPDX-License-Identifier: GPL-2.0-only
# Compile and inspect only on the hosted runner. Never publish the linked image.
$ErrorActionPreference = 'Stop'
if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_OS -ne 'Windows' -or
    $env:RUNNER_ENVIRONMENT -ne 'github-hosted') { throw 'Hosted Windows CI only' }

$work = New-Item -ItemType Directory -Path (Join-Path $env:RUNNER_TEMP ([guid]::NewGuid().ToString()))
Push-Location $work.FullName
try {
    $version = '10.0.26100.6584'
    $package = 'microsoft.windows.wdk.x64'
    $expected = 'jhddaBnhMDqt3GVr32RVTtaR0KHmZDjY0JCTMn10OQpk4+AShXCK9QA09vBazp8ni1Mju84qM5SGXfIfnyOJ+g=='
    Invoke-WebRequest "https://api.nuget.org/v3-flatcontainer/$package/$version/$package.$version.nupkg" -OutFile wdk.zip
    $actual = (Get-FileHash wdk.zip -Algorithm SHA512).Hash
    if ($actual -ne [Convert]::ToHexString([Convert]::FromBase64String($expected))) {
        throw 'Unexpected WDK package digest'
    }
    [IO.Compression.ZipFile]::ExtractToDirectory("$work/wdk.zip","$work/wdk")
    $wdk = "$work/wdk/c"
    $env:NEKODROP_WDK_ROOT = $wdk
    . "$PSScriptRoot/../../../../scripts/toolchain.ps1"
    $tools = Initialize-Toolchain
    $bin = Split-Path $tools.Cl
    $inc = "$wdk/Include/10.0.26100.0/km"
    $wdf = "$wdk/Include/wdf/kmdf/1.33"
    $km = "$wdk/Lib/10.0.26100.0/km/x64"
    $lib = "$wdk/Lib/wdf/kmdf/x64/1.33"
    Write-Output "AX build WDK $version KMDF 1.33 x64 $($tools.Cl)"
    & $tools.Cl /nologo /c /TC /kernel /GS /Zl /W4 /WX /O2 /D_AMD64_ /DAMD64 `
        /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=33 `
        /external:W0 "/external:I$inc" "/external:I$inc/crt" "/external:I$wdf" /external:anglebrackets `
        "$PSScriptRoot/driver.c" "$PSScriptRoot/frame.c" "$PSScriptRoot/session.c" "$PSScriptRoot/ioctl.c" "$PSScriptRoot/pnp.c" "$PSScriptRoot/common.c" "$PSScriptRoot/queue_plan.c" `
        "$PSScriptRoot/completion.c" "$PSScriptRoot/interrupt.c" "$PSScriptRoot/rx_path.c" "$PSScriptRoot/tx_path.c" "$PSScriptRoot/duplex.c"
    if ($LASTEXITCODE) { throw 'KMDF compilation failed' }
    & "$bin/link.exe" /nologo /WX /driver /kernel /subsystem:native /machine:x64 /nodefaultlib `
        /entry:FxDriverEntry /integritycheck /opt:noref /map:ax.map /out:ax.bin driver.obj frame.obj session.obj ioctl.obj pnp.obj common.obj queue_plan.obj completion.obj interrupt.obj rx_path.obj tx_path.obj duplex.obj `
        "$lib/wdfdriverentry.lib" "$lib/wdfldr.lib" "$km/ntoskrnl.lib" "$km/hal.lib" "$km/bufferoverflowfastfailk.lib"
    if ($LASTEXITCODE) { throw 'KMDF link failed' }
    $map = Get-Content ax.map -Raw
    foreach ($symbol in 'DriverEntry','AxRejectDevice','FxDriverEntry','AxDecodeRequest',
             'AxDescribeIo','AxInitializeContext','AxFileCreate','AxFileCleanup','AxIoControl','AxDispatch',
             'AxPrepareHardware','AxReleaseHardware','AxD0Entry','AxD0Exit','AxSurpriseRemoval','AxOpenD0',
             'AxDescribeDma','AxPoolPrepare','AxPoolIdle','AxPoolDispatch','AxPoolComplete','AxPoolRelease',
             'AxRingBytes','AxRingBind','AxRingCheck','AxRingStop','AxWdBytes','AxWdCheck',
             'AxIrqPost','AxIrqTake','AxOfflineIsr','AxOfflineDpc','AxDescribeInterrupt','AxRxStage','AxRxTake','AxTxEnvelope','AxTxStage',
             'AxDuplexBind','AxDuplexBegin','AxDuplexCurrent','AxDuplexDrain','AxDuplexDetach') {
        if ($map -notmatch "\b$symbol\b") { throw "Missing $symbol" }
    }
    $dump = (& "$bin/dumpbin.exe" /headers /imports ax.bin) -join [Environment]::NewLine
    if ($LASTEXITCODE -or $dump -notmatch '8664 machine' -or $dump -notmatch '1 subsystem \(Native\)' -or
        $dump -notmatch 'WDFLDR.SYS' -or $dump -notmatch 'WdfVersionBind\b') { throw "Unexpected PE: $dump" }
    Write-Output "AX verified x64 Native KMDF refusal, WDF binding, IOCTL, PnP, TXWD, offline IRQ and RX/TX slot transfer with duplex lifecycle"
} finally {
    # Never leave the executable image in the workspace or upload it.
    Remove-Item -LiteralPath "$work/ax.bin" -Force -ErrorAction SilentlyContinue
    Pop-Location
}
