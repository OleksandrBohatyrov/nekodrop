# SPDX-License-Identifier: GPL-2.0-only
"""Read-only regression checks for the reviewed, refusal-only KMDF build."""
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[2]
AX = ROOT / "rtw89radio/experimental/rtl8852a"
KMDF = AX / "kmdf"
SOURCES = ("driver frame session ioctl pnp common queue_plan completion interrupt "
           "rx_path tx_path duplex").split()


def compact(text):
    return re.sub(r"\s+", "", re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.S))


class OfflineBoundary(unittest.TestCase):
    def test_refusal_only(self):
        source = compact((KMDF / "driver.c").read_text(encoding="utf-8"))
        self.assertEqual(source, compact("""
            #include <ntddk.h>
            #include <wdf.h>
            DRIVER_INITIALIZE DriverEntry;
            EVT_WDF_DRIVER_DEVICE_ADD AxRejectDevice;
            _Use_decl_annotations_
            NTSTATUS AxRejectDevice(WDFDRIVER driver, PWDFDEVICE_INIT init) {
                UNREFERENCED_PARAMETER(driver);
                UNREFERENCED_PARAMETER(init);
                return STATUS_NOT_SUPPORTED;
            }
            _Use_decl_annotations_
            NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry) {
                WDF_DRIVER_CONFIG config;
                WDF_DRIVER_CONFIG_INIT(&config, AxRejectDevice);
                return WdfDriverCreate(driver, registry, WDF_NO_OBJECT_ATTRIBUTES,
                                       &config, WDF_NO_HANDLE);
            }
        """))

    def test_build_inputs(self):
        script = (KMDF / "build.ps1").read_text(encoding="utf-8")
        self.assertCountEqual(re.findall(r'"\$PSScriptRoot/(\w+)\.c"', script), SOURCES)
        self.assertCountEqual(re.findall(r"\b(\w+)\.obj\b", script), SOURCES)
        self.assertIn("/entry:FxDriverEntry", script)
        self.assertIn("finally {", script)
        self.assertIn('Remove-Item -LiteralPath "$work/ax.bin"', script)
        self.assertNotRegex(script.lower().replace("wdfldr.sys", ""),
                            r"\.(?:cpp|sys|inf|cat)\b|\b(?:pnputil|signtool)\b")
        self.assertNotRegex((ROOT / "rtw89radio/CMakeLists.txt").read_text(encoding="utf-8").lower(),
                            r"experimental/rtl8852a|kmdf/")

    def test_inactive_hardware(self):
        ioctl = compact((KMDF / "ioctl.c").read_text(encoding="utf-8"))
        self.assertIn("AxPoolPrepare(&d->pool,NULL,NULL);KeReleaseSpinLock(&d->lock,irql);"
                      "returnSTATUS_DEVICE_CONFIGURATION_ERROR;", ioctl)
        self.assertIn("WdfDeviceInitSetExclusive(init,TRUE);", ioctl)
        self.assertIn('L"D:P(A;;GA;;;SY)"', ioctl)
        self.assertIn("METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS", ioctl)
        irq = compact((KMDF / "interrupt.c").read_text(encoding="utf-8"))
        self.assertIn("UNREFERENCED_PARAMETER(messageId);returnFALSE;}", irq)
        self.assertIn("UNREFERENCED_PARAMETER(associated);}", irq)
        link = compact((AX / "offline_link.cpp").read_text(encoding="utf-8"))
        self.assertIn("caseRADIO_LINK_TX:returnStatus::tx_disabled;", link)

    def test_no_direct_hardware_calls(self):
        # A source tripwire, not a proof about macros or indirect calls.
        forbidden = (r"\b(?:Wdf(?:DeviceCreate\w*|IoQueueCreate|InterruptCreate|Dma\w*|CommonBuffer\w*)"
                     r"|MmMapIoSpace\w*|IoGetDmaAdapter|(?:READ|WRITE)_(?:REGISTER|PORT)_\w+)\s*\(")
        for path in [*(KMDF / (name + ".c") for name in SOURCES), *KMDF.glob("*.h")]:
            with self.subTest(path=path.name):
                self.assertNotRegex(path.read_text(encoding="utf-8"), forbidden)


if __name__ == "__main__":
    unittest.main(verbosity=2)
