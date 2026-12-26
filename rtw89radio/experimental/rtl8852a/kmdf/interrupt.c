// SPDX-License-Identifier: GPL-2.0-only
// Compile-only signature check. Never registered. No claimed interrupt source.
#include <ntddk.h>
#include <wdf.h>

EVT_WDF_INTERRUPT_ISR AxOfflineIsr;
EVT_WDF_INTERRUPT_DPC AxOfflineDpc;

_Use_decl_annotations_
BOOLEAN AxOfflineIsr(WDFINTERRUPT interrupt, ULONG messageId)
{
    UNREFERENCED_PARAMETER(interrupt);
    UNREFERENCED_PARAMETER(messageId);
    return FALSE;
}

_Use_decl_annotations_
VOID AxOfflineDpc(WDFINTERRUPT interrupt, WDFOBJECT associated)
{
    UNREFERENCED_PARAMETER(interrupt);
    UNREFERENCED_PARAMETER(associated);
}

void AxDescribeInterrupt(PWDF_INTERRUPT_CONFIG config)
{
    WDF_INTERRUPT_CONFIG_INIT(config, AxOfflineIsr, AxOfflineDpc);
}
