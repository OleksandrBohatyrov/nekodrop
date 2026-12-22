// SPDX-License-Identifier: GPL-2.0-only
// Test-only adapter for xiaoyueRX/devourer 5392cec53545c352c12bdf42880c4941c844d592.
// Uses pure header helpers. Neither PcieTransportWin nor a HAL is linked.
#include "fixtures.h"
#include "mock.h"

#include <algorithm>
#include <PcieDmaAxDesc.h>
#include <kestrel/FrameParserKestrel.h>
#include <kestrel/MacRegAx.h>
#include <kestrel/TxDescKestrel.h>

namespace {
using namespace axlab;
using namespace axlab::fixtures;
namespace reg = kestrel::reg;

Page b_unicast_page() {
  // Mirror the PCIe-specific patch in PcieDmaAx::submit_wd on the same
  // non-aggregated ACH0 unicast that encode() models.
  const std::array<uint8_t, unicast.length> data{8};
  kestrel::TxRate rate{};
  rate.rate = static_cast<uint16_t>(unicast.rate);
  const auto body = kestrel::build_data_txdesc(data.data(), unicast.length, rate,
      static_cast<uint8_t>(unicast.mac_id), static_cast<uint16_t>(unicast.sequence));
  Page page{};
  CHECK(body.size() == 48 + data.size());
  std::copy_n(body.begin(), 48, page.begin());
  const auto d0 = kestrel::detail::rd_le32(page.data());
  kestrel::txd_put_le32(page.data(), (d0 & ~kestrel::txd::STF_MODE) | (1u << 7));
  kestrel::txd_put_le32(page.data() + 4, 1u << 26);
  kestrel::txd_put_le32(page.data() + 48, unicast.page | 0x8000u);
  devourer::pcie_ax::addr_info_write_v0(page.data() + 56, unicast.length,
                                         true, unicast.address);
  return page;
}

// B-only quiesce_ops followed by the two B idle checks in HalKestrel.
// This comparison never controls the A lifecycle or releases a resource.
bool b_observes_idle(MockPcie& bus) {
  constexpr auto stop = static_cast<Reg>(reg::R_AX_PCIE_DMA_STOP1);
  constexpr auto init = static_cast<Reg>(reg::R_AX_PCIE_INIT_CFG1);
  constexpr auto busy = static_cast<Reg>(reg::R_AX_PCIE_DMA_BUSY1);
  for (const Step step : {
           Step{Action::set, stop, reg::B_AX_STOP_PCIEIO},
           Step{Action::clear, init, reg::B_AX_TXHCI_EN | reg::B_AX_RXHCI_EN},
           Step{Action::set, stop, reg::PCIE_DMA_STOP1_CHANS_8852B | reg::B_AX_STOP_WPDMA}})
    if (bus.update(step) != Error::none) return false;

  for (auto mask : {reg::PCIE_DMA_BUSY1_CHANS_8852B, reg::PCIE_DMA_BUSY1_RX}) {
    bool idle = false;
    for (unsigned i = 0; i < 10; ++i) {
      uint32_t value{};
      if (bus.read(busy, value) != Error::none) return false;
      if (!(value & mask)) {
        idle = true;
        break;
      }
      bus.advance_us(10);
    }
    if (!idle) return false;
  }
  return true;
}
} // namespace

void compare_devourer() {
  const auto a = encode(unicast);
  CHECK(a == expected);
  auto b_expected = expected;
  b_expected[7] = 4;  // B patches addr_info count in body DW1
  b_expected[43] = 0; // B monitor policy leaves info DW4 RTS bits clear
  CHECK(b_unicast_page() == b_expected);

  for (auto bytes : {std::span<const uint8_t>(short_rx), std::span<const uint8_t>(long_rx)}) {
    kestrel::KestrelRxFrame b{};
    CHECK(kestrel::parse_rx_8852b(bytes.data(), bytes.size(), b));
    const auto rx = decode(bytes);
    CHECK(rx && rx->length == b.payload_len && bytes.data() + rx->offset == b.payload);
    CHECK(rx->rate == b.rx_rate && rx->bandwidth == b.bw && rx->long_form == b.long_rxd);
    CHECK(rx->address_match == b.a1_match && rx->crc_error == b.crc_err && rx->icv_error == b.icv_err);
    CHECK(!kestrel::parse_rx_8852b(bytes.data(), bytes.size() - 1, b));
  }

  for (const auto& [reg_id, busy] : std::array<std::pair<Reg, uint32_t>, 4>{{
           {Reg::busy1, 0}, {Reg::busy1, 1}, {Reg::busy1, 0x1000}, {Reg::busy2, 1}}}) {
    MockPcie bus_a, bus_b;
    bus_a.words[reg_id] = bus_b.words[reg_id] = busy;
    bus_b.id.device = 0xb852;
    MockPower power;
    MockFirmware fw;
    DmaModel dma(bus_a, power, fw);
    CHECK(dma.adopt() == Error::none);
    CHECK(dma.shutdown() == (busy ? Error::timeout : Error::none));
    CHECK(b_observes_idle(bus_b) == !(reg_id == Reg::busy1 && busy == 1));
    CHECK(bus_b.words[Reg::stop1] == 0x1f0f00 && !bus_b.words.contains(Reg::stop2));
    CHECK(bus_a.words[Reg::stop1] == 0x1fff00 && bus_a.words[Reg::stop2] == 3);
  }
}
