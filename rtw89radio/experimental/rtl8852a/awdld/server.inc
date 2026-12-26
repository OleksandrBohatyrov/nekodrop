// SPDX-License-Identifier: GPL-2.0-only
// Included only in the Windows integration build to reuse Rig and action_rx.
namespace {
void transfer(HANDLE endpoint, uint8_t* data, size_t count, bool writing) {
  while (count) {
    DWORD done = 0;
    const auto length = static_cast<DWORD>(count);
    const auto ok = writing ? WriteFile(endpoint,data,length,&done,nullptr)
                            : ReadFile(endpoint,data,length,&done,nullptr);
    CHECK(ok && done && done <= length);
    data += done;
    count -= done;
  }
}

void virtual_tx(std::string_view id) {
  CHECK(id == "1" || id == "7" || id == "8");
  auto input = GetStdHandle(STD_INPUT_HANDLE), output = GetStdHandle(STD_OUTPUT_HANDLE);
  CHECK(GetFileType(input) == FILE_TYPE_PIPE && GetFileType(output) == FILE_TYPE_PIPE);
  axlab::rings::tx_fixture::Sender sender(2);
  for (unsigned count = 0;; ++count) {
    uint16_t length = 0;
    transfer(input,reinterpret_cast<uint8_t*>(&length),2,false);
    if (!length) {
      CHECK(count >= 2 && sender.bridge.counts().released == count);
      CHECK(sender.bridge.stop() && AxPoolRelease(&sender.pool));
      transfer(output,reinterpret_cast<uint8_t*>(&length),2,true);
      return;
    }
    CHECK(count < 259 && length >= 40 && length <= 2048);
    Wire frame(length);
    transfer(input,frame.data(),length,false);
    CHECK(frame[0] == (count < 2 ? 0xd0 : 8));
    auto copy = sender.bridge.loopback(static_cast<unsigned>(id.front()-'0'),frame);
    CHECK(copy && *copy == frame);
    transfer(output,reinterpret_cast<uint8_t*>(&length),2,true);
    transfer(output,copy->data(),copy->size(),true);
  }
}

Wire read_command(HANDLE endpoint) {
  Wire wire(8);
  transfer(endpoint,wire.data(),wire.size(),false);
  uint32_t length = 0;
  std::memcpy(&length,wire.data()+4,sizeof(length));
  CHECK(length <= RADIO_LINK_MAX_PAYLOAD);
  wire.resize(8+length);
  transfer(endpoint,wire.data()+8,length,false);
  return wire;
}

void client_session(HANDLE endpoint, std::string_view mode) {
  CHECK(GetFileType(endpoint) == FILE_TYPE_PIPE);
  unsigned source = 0;
  if (mode.starts_with("duplex_")) {
    mode.remove_prefix(7);
    CHECK(mode.size() > 2 && mode[1] == '_');
    source = static_cast<unsigned>(mode[0]-'0');
    CHECK(source == 1 || source == 7 || source == 8);
    mode.remove_prefix(2);
    CHECK(mode == "pair_mesh" || mode == "pair_ip" || mode == "pair_relay");
  }
  const bool owl = mode.starts_with("owl_");
  const bool pair = mode.starts_with("pair_");
  const bool ip = mode == "pair_ip";
  const bool mesh = mode == "pair_mesh";
  CHECK(pair || owl || mode == "exchange" || mode == "queue_limit" || mode == "version" || mode == "truncated" ||
        mode == "oversized" || mode == "replacement");
  Rig r;
  axlab::rings::DuplexDevice device;
  link::Offline radio(r.bus,source ? &device : nullptr,source);
  auto hello = radio.connect(r.s,6);
  CHECK(hello && hello->size() == 16);
  if (mode == "version") (*hello)[8] = 2;
  transfer(endpoint,hello->data(),3,true);
  transfer(endpoint,hello->data()+3,hello->size()-3,true);
  if (mode != "version") {
    for (auto type : {RADIO_LINK_SET_BSSID_FILTER,RADIO_LINK_SET_ADDRESS,RADIO_LINK_SET_CHANNEL}) {
      auto cmd = read_command(endpoint);
      CHECK(cmd[0] == type && radio.command(cmd) == link::Status::ok);
    }
    CHECK(radio.channel() == 149);
    if (pair || owl) {
      auto input = GetStdHandle(STD_INPUT_HANDLE);
      CHECK(GetFileType(input) == FILE_TYPE_PIPE);
      unsigned count = 0;
      unsigned sent = 0;
      uint8_t interrupted = 0;
      auto output = GetStdHandle(STD_OUTPUT_HANDLE);
      if (source) CHECK(GetFileType(output) == FILE_TYPE_PIPE && radio.generation());
      while (pair || count < 4) {
        uint16_t length = 0;
        transfer(input,reinterpret_cast<uint8_t*>(&length),sizeof(length),false);
        CHECK(!interrupted || !length);
        // Private fixture framing only. The radio_link TX command stays disabled.
        if (source && (length & 0x8000)) {
          const unsigned op = length >> 12;
          length &= 0xfff;
          CHECK((op == 8 || ((op == 9 || op == 10) && ip && source == 1 && sent >= 3)) &&
                length >= 40 && length <= 2048 && sent < 259);
          Wire frame(length);
          transfer(input,frame.data(),length,false);
          CHECK(frame[0] == (sent < 2 ? 0xd0 : 8) && radio.channel() == 149);
          const auto gen = radio.generation();
          auto lease = device.begin(gen,AxSending,frame);
          CHECK(lease);
          if (op != 8) {
            if (op == 9) CHECK(!device.stop(gen));
            else CHECK(device.remove(gen));
            CHECK(!device.complete(*lease) && !device.complete(*lease));
            CHECK(!device.begin(gen,AxSending,frame));
            CHECK(device.state() == (op == 9 ? AxVacant : AxQuarantine));
            interrupted = static_cast<uint8_t>(op);
            transfer(output,&interrupted,1,true);
            continue;
          }
          auto copy = device.complete(*lease);
          CHECK(copy && *copy == frame);
          ++sent;
          transfer(output,reinterpret_cast<uint8_t*>(&length),2,true);
          transfer(output,copy->data(),copy->size(),true);
          continue;
        }
        if (pair && !length) {
          CHECK(!source || sent >= 2);
          CHECK(count >= (mesh ? 4u : ip || mode == "pair_relay" ? 2u : 3u));
          auto idle = read_command(endpoint);
          CHECK(idle.size() == 9 && idle[0] == RADIO_LINK_SET_CHANNEL && !idle[8]);
          CHECK(radio.command(idle) == link::Status::ok);
          break;
        }
        ++count;
        CHECK(count <= (mesh ? 259u : ip ? 257u : mode == "pair_relay" ? 65u : 32u));
        CHECK(length >= 40 && length <= 2048);
        Wire packet(16+length,0);
        packet[0] = static_cast<uint8_t>(length);
        packet[1] = static_cast<uint8_t>(length >> 8);
        transfer(input,packet.data()+16,length,false);
        const bool data = pair && count > (mesh ? 4u : 2u);
        auto receive_data = [&] {
          if (mesh) return radio.receive_mesh(packet,149,-42);
          return ip ? radio.receive_virtual_ip(packet,149,-42)
                    : radio.receive_virtual_data(packet,149,-42);
        };
        if (mesh && data && (packet[20] & 1)) {
          CHECK(length >= 88);
          CHECK(std::get<link::Status>(radio.receive_virtual_ip(packet,149,-42)) == link::Status::bad_frame);
          for (size_t pos : {9u,47u,63u,79u}) {
            packet[16+pos] ^= 1;
            CHECK(std::get<link::Status>(receive_data()) == link::Status::filtered);
            packet[16+pos] ^= 1;
          }
        }
        if (data && count == 3) {
          CHECK(length >= 80);
          CHECK(std::get<link::Status>(radio.receive(packet,149,-42)) == link::Status::bad_frame);
          for (size_t pos : {4u,16u,24u,38u,44u}) {
            packet[16+pos] ^= 2;
            auto rejected = receive_data();
            CHECK(std::get<link::Status>(rejected) ==
                  (pos < 24 ? link::Status::filtered : link::Status::bad_frame));
            packet[16+pos] ^= 2;
          }
        }
        if (ip && count == 3) {
          CHECK(std::get<link::Status>(radio.receive_virtual_data(packet,149,-42)) == link::Status::bad_frame);
          const auto protocol = packet[16+46];
          packet[16+46] = 253;
          CHECK(std::get<link::Status>(receive_data()) == link::Status::bad_frame);
          packet[16+46] = protocol;
          packet[16+63] ^= 1;
          CHECK(std::get<link::Status>(receive_data()) == link::Status::filtered);
          packet[16+63] ^= 1;
        }
        const auto before_copy = radio.copied();
        auto result = data ? receive_data()
                           : radio.receive(packet,149,mode == "owl_weak" ? -90 : -42);
        CHECK(radio.copied() == before_copy+1 && radio.buffer_state() == AxRingOwned);
        CHECK(std::holds_alternative<link::Reception>(result));
        auto& rx = std::get<link::Reception>(result);
        CHECK(data ? !rx.schedule : rx.schedule && rx.schedule->front() == 149);
        transfer(endpoint,rx.wire.data(),rx.wire.size(),true);
        if (pair) continue;
        auto slot = read_command(endpoint);
        CHECK(slot.size() == 9 && slot[0] == RADIO_LINK_SET_CHANNEL);
        CHECK(slot[8] == (count == 4 ? 0 : 149) && radio.command(slot) == link::Status::ok);
      }
      CHECK(!radio.cycle().pending_page() && !radio.tx_allowed);
      CHECK(CloseHandle(endpoint));
      const auto status = radio.disconnect();
      CHECK(status == (interrupted == 10 ? Error::invalid_state : Error::none));
      CHECK(radio.buffer_state() == (interrupted == 10 ? AxQuarantine : AxVacant));
      CHECK(r.bus.ownership() == Ownership::free);
      return;
    }
    auto packet = action_rx();
    constexpr uint8_t address[]{2,0,0,0,0,1};
    std::copy_n(address,6,packet.begin()+20);
    if (mode == "replacement") {
      const auto count = r.bus.log.size();
      ++r.bus.instance;
      CHECK(std::get<link::Status>(radio.receive(packet,149,-42)) == link::Status::changed);
      CHECK(r.bus.log.size() == count && r.bus.ownership() == Ownership::quarantined);
      CHECK(radio.disconnect() == Error::wrong_device);
      CHECK(CloseHandle(endpoint));
      return;
    }
    Wire batch;
    for (unsigned i=0; i<2; ++i) {
      auto rx = std::get<link::Reception>(radio.receive(packet,149,-42));
      CHECK(radio.copied() == i+1 && radio.buffer_state() == AxRingOwned);
      CHECK(rx.schedule && rx.wire.size() == 142);
      batch.insert(batch.end(),rx.wire.begin(),rx.wire.end());
      ++packet[31];
    }
    if (mode == "queue_limit") {
      // Larger than the patched client slot, still inside radio_link MAX_PAYLOAD.
      Wire excess(8+12801,0);
      excess[0] = RADIO_LINK_RX;
      excess[4] = 1;
      excess[5] = 50;
      transfer(endpoint,excess.data(),excess.size(),true);
    }
    if (mode == "truncated") batch.resize(141);
    if (mode == "oversized") batch = {2,0,0,0,1,64,0,0};
    transfer(endpoint,batch.data(),batch.size(),true);
    if (mode == "exchange" || mode == "queue_limit") {
      auto tx = read_command(endpoint);
      CHECK(tx.size() == 142 && tx[0] == RADIO_LINK_TX);
      CHECK(std::equal(tx.begin()+8,tx.end(),batch.begin()+150));
      CHECK(radio.command(tx) == link::Status::tx_disabled && !radio.cycle().pending_page());
    }
  }
  CHECK(CloseHandle(endpoint));
  CHECK(radio.disconnect() == Error::none && r.bus.ownership() == Ownership::free);
}
}
