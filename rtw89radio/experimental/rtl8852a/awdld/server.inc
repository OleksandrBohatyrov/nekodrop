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
  CHECK(mode == "exchange" || mode == "queue_limit" || mode == "version" || mode == "truncated" ||
        mode == "oversized" || mode == "replacement");
  Rig r;
  link::Offline radio(r.bus);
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
