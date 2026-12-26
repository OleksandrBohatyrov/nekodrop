// SPDX-License-Identifier: GPL-2.0-only
#include "offline_link.h"
#include "awdl_policy.h"
#include "awdl_schedule.h"
#include "rtw89_radiotap.h"
#include <algorithm>
#include <bit>
#include <cstring>

namespace axlab::link {
namespace {
static_assert(std::endian::native == std::endian::little);
static_assert(RADIO_LINK_VERSION == 3 && sizeof(radio_link_header) == 8 &&
              sizeof(radio_link_hello) == 8);
constexpr Mac awdl_bssid{0x00,0x25,0x00,0xff,0x94,0x73}; // rtw89_rx.h
bool matches(fw::Bytes bytes, const Mac& mac) {
  return std::equal(mac.begin(),mac.end(),bytes.begin());
}
}

Status Offline::check() {
  if (cycle_.phase() != bringup::Phase::simulated_ready) return Status::inactive;
  if (!cycle_.same_device()) {
    disconnect(); // close_pass refuses to touch a replacement
    return Status::changed;
  }
  return Status::ok;
}

std::optional<Wire> Offline::connect(const bringup::Scenario& s, uint8_t channel) {
  if (!awdl::fixed_schedule_channel(channel)) return {};
  const radio_link_hello hello{RADIO_LINK_VERSION,channel,20,{0,0}};
  const radio_link_header header{RADIO_LINK_HELLO,0,sizeof(hello)};
  Wire message(sizeof(header)+sizeof(hello));
  std::memcpy(message.data(),&header,sizeof(header));
  std::memcpy(message.data()+sizeof(header),&hello,sizeof(hello));
  const auto depth = s.depth;
  const auto capacity = AxRingBytes(depth);
  if (!capacity || cycle_.phase() != bringup::Phase::cold) return {};
  Wire storage(device_ ? 0 : capacity);
  if (!cycle_.start(s)) return {};
  // The legacy RX-only path mirrors Cycle's zero-based bank. Duplex fixtures
  // use the shared 4Q pool after Cycle has confirmed its simulated idle check.
  constexpr AxWindow raw{0x10000,0x1320,2}, translated{0x100000000,0x1320,2};
  const AxResources resources{&raw,&translated,1,1,capacity};
  const AxMapping mapping{AxLogical,0,capacity,1,1};
  const auto& trace = cycle_.trace();
  const bool preflight = std::find(trace.begin(),trace.end(),
      bringup::Point{bringup::Pass::full,bringup::Stage::idle}) != trace.end();
  if (device_) {
    if (!preflight || !cycle_.held() || !(generation_ = device_->start(source_))) {
      cycle_.shutdown();
      return {};
    }
  } else if (!AxPoolPrepare(&pool_,&resources,&mapping) || !AxPoolEnter(&pool_) ||
      !AxPoolIdle(&pool_,pool_.epoch,preflight && cycle_.held()) ||
      !AxRingBind(&pool_,this,AxPoolOpen(&pool_,this),depth)) {
    AxPoolRemove(&pool_);
    cycle_.shutdown();
    return {};
  }
  shadow_.swap(storage);
  channel_ = channel;
  return message;
}

Error Offline::disconnect() {
  const auto result = cycle_.shutdown();
  if (device_ && generation_) {
    if (result != Error::none) device_->remove(generation_);
    if (device_->state() == AxRingOwned && !device_->stop(generation_)) return Error::invalid_state;
    if (device_->state() != AxVacant && result == Error::none) return Error::invalid_state;
  }
  if (pool_.state == AxRingOwned) {
    if (!AxRingStop(&pool_,!path_.pending.sequence,result == Error::none) ||
        !AxPoolRelease(&pool_))
      return result == Error::none ? Error::invalid_state : result;
    shadow_.clear();
  }
  return result;
}

bool Offline::copy_rx(fw::Bytes input, Wire& output) {
  if (device_) {
    auto lease = device_->begin(generation_,AxReceiving,input);
    if (!lease) return false;
    auto copy = device_->complete(*lease);
    if (!copy) return false;
    output = std::move(*copy);
    ++path_.copied;
    return true;
  }
  auto* bank = cycle_.rx_bank();
  if (!bank || pool_.state != AxRingOwned) return false;
  const uint32_t info = 0xc000u | static_cast<uint32_t>(input.size()+4) |
                        (static_cast<uint32_t>(path_.copied & 0x1fff) << 16);
  auto item = bank->arrive(rings::Queue::rxq,info);
  auto* entry = std::get_if<rings::Item>(&item);
  if (!entry || entry->written != input.size()+4 || entry->tag != info >> 16) return false;
  const auto t = entry->ticket;
  AxRxTicket ticket{&pool_,pool_.epoch,pool_.life.session.generation,t.generation,
                    static_cast<unsigned>(t.queue),t.index,info};
  return AxRxStage(&path_,&pool_,ticket,entry->descriptor.data(),entry->descriptor.size(),
                   input.data(),input.size(),shadow_.data(),shadow_.size()) &&
         AxRxTake(&path_,&pool_,ticket,shadow_.data(),shadow_.size(),output.data(),output.size()) &&
         bank->consume(t) == rings::Status::ok;
}

Status Offline::command(fw::Bytes message) {
  if (auto state = check(); state != Status::ok) return state;
  radio_link_header header{};
  if (message.size() < sizeof(header)) return Status::malformed;
  std::memcpy(&header,message.data(),sizeof(header));
  const auto body = message.subspan(sizeof(header));
  if (header.reserved || header.length > RADIO_LINK_MAX_PAYLOAD ||
      header.length != body.size()) return Status::malformed;

  switch (header.type) {
  case RADIO_LINK_SET_CHANNEL:
    if (body.size() != 1) return Status::malformed;
    if (!body[0]) return Status::ok; // idle schedule entry
    if (!awdl::fixed_schedule_channel(body[0])) return Status::unsupported;
    channel_ = body[0];
    return Status::ok;
  case RADIO_LINK_SET_ADDRESS:
  case RADIO_LINK_SET_BSSID_FILTER: {
    Mac mac{};
    if (body.size() != mac.size()) return Status::malformed;
    std::copy(body.begin(),body.end(),mac.begin());
    if (header.type == RADIO_LINK_SET_ADDRESS) {
      if ((mac[0] & 1) || mac == Mac{}) return Status::malformed;
      if (device_ && mac != Mac{2,0,0,0,0,static_cast<uint8_t>(source_)}) return Status::filtered;
      address_ = mac;
    } else {
      filter_ = mac;
    }
    return Status::ok;
  }
  case RADIO_LINK_TX:
    return Status::tx_disabled;
  default:
    return Status::unsupported;
  }
}

Result Offline::receive(fw::Bytes bytes, uint8_t channel, int8_t dbm) {
  return receive_frame(bytes,channel,dbm,Frame::action);
}

Result Offline::receive_virtual_data(fw::Bytes bytes, uint8_t channel, int8_t dbm) {
  return receive_frame(bytes,channel,dbm,Frame::fixture);
}

Result Offline::receive_virtual_ip(fw::Bytes bytes, uint8_t channel, int8_t dbm) {
  return receive_frame(bytes,channel,dbm,Frame::ip);
}

Result Offline::receive_mesh(fw::Bytes bytes, uint8_t channel, int8_t dbm) {
  return receive_frame(bytes,channel,dbm,Frame::mesh);
}

// Fixed three-node lab. Only mDNS and solicited-node traffic may fan out.
static bool mesh_frame(fw::Bytes frame, const Mac& local) {
  const auto ip = frame.subspan(40);
  const auto member = [](uint8_t id) { return id == 1 || id == 7 || id == 8; };
  const auto unicast = [](uint8_t id) {
    std::array<uint8_t,16> addr{0xfe,0x80};
    addr.back() = id;
    return addr;
  };
  const uint8_t src = frame[15], dst = local[5];
  if (ip.size() < 48 || ip.size() > 1280 || !ip[7] || !member(src) || !member(dst) ||
      src == dst || local != Mac{2,0,0,0,0,dst} ||
      !matches(frame.subspan(10),Mac{2,0,0,0,0,src}) ||
      !std::equal(ip.begin()+8,ip.begin()+24,unicast(src).begin())) return false;
  if (ip[6] == 17) {
    std::array<uint8_t,16> group{0xff,2};
    group.back() = 0xfb;
    return matches(frame.subspan(4),Mac{0x33,0x33,0,0,0,0xfb}) &&
           std::equal(group.begin(),group.end(),ip.begin()+24) && ip[7] == 255 &&
           ip[40] == 0x14 && ip[41] == 0xe9 && ip[42] == 0x14 && ip[43] == 0xe9 &&
           ip[44] == ip[4] && ip[45] == ip[5];
  }
  if (ip[6] == 58) {
    if (ip.size() != 72 || ip[7] != 255 || ip[41] || ip[65] != 1 ||
        !matches(ip.subspan(66),Mac{2,0,0,0,0,src})) return false;
    const auto target = ip[63];
    if (!member(target) || !std::equal(ip.begin()+48,ip.begin()+64,unicast(target).begin()))
      return false;
    if (ip[40] == 135) {
      std::array<uint8_t,16> group{0xff,2};
      group[11] = 1;
      group[12] = 0xff;
      group[15] = target;
      return ip[64] == 1 && target != src &&
             matches(frame.subspan(4),Mac{0x33,0x33,0xff,0,0,target}) &&
             std::equal(group.begin(),group.end(),ip.begin()+24);
    }
    if (ip[40] != 136 || ip[64] != 2 || target != src) return false;
  } else if (ip[6] != 6 || ip.size() < 60) return false;
  return matches(frame.subspan(4),local) &&
         std::equal(ip.begin()+24,ip.begin()+40,unicast(dst).begin());
}

Result Offline::receive_frame(fw::Bytes bytes, uint8_t channel, int8_t dbm, Frame kind) {
  const bool data = kind != Frame::action;
  if (auto state = check(); state != Status::ok) return state;
  if (channel != channel_) return Status::wrong_channel;
  if (dbm < -110 || dbm > 0) return Status::malformed;
  if (bytes.size() < 16 || bytes.size() > 11494) return Status::bad_frame;
  Wire copy(bytes.size());
  if (!copy_rx(bytes,copy)) {
    if (device_) device_->remove(generation_);
    else AxPoolRemove(&pool_);
    cycle_.shutdown();
    return Status::ring_failure;
  }
  // Decode only the owned copy, after returning the slot to the bank.
  const auto rx = decode(copy);
  if (!rx || rx->crc_error || rx->icv_error || rx->offset + rx->length != copy.size())
    return Status::bad_frame;
  const auto frame = fw::Bytes(copy).subspan(rx->offset,rx->length);
  if ((!data && !awdl::is_awdl_action(frame.data(),frame.size())) || frame.size() < 40 ||
      (frame[1] & 0xc7) || (frame[22] & 0x0f)) return Status::bad_frame;
  if (!matches(frame.subspan(16),awdl_bssid) ||
      (filter_ != Mac{} && !matches(frame.subspan(16),filter_)) ||
      (!(frame[4] & 1) && (address_ == Mac{} || !matches(frame.subspan(4),address_))))
    return Status::filtered;
  Reception out;
  if (data) {
    // Unaggregated OWL Data + LLC + AWDL + IPv6.
    constexpr uint8_t prefix[]{0xaa,0xaa,3,0,0x17,0xf2,8,0,3,4};
    if (frame.size() < 80 || frame[0] != 8 || frame[1] || (kind != Frame::mesh && (frame[4] & 1)) ||
        (frame[10] & 1) || matches(frame.subspan(10),Mac{}) || matches(frame.subspan(10),address_) ||
        !std::equal(std::begin(prefix),std::end(prefix),frame.begin()+24) ||
        frame[36] || frame[37] || frame[38] != 0x86 || frame[39] != 0xdd ||
        (frame[40] >> 4) != 6 ||
        frame.size()-80 != (size_t{frame[44]} << 8) + frame[45]) return Status::bad_frame;
    if (kind == Frame::mesh) {
      if (!mesh_frame(frame,address_)) return Status::filtered;
    } else if (kind == Frame::ip) {
      // Only fixed virtual unicast endpoints. The stack verifies transport checksums.
      const auto ip = frame.subspan(40);
      if (ip.size() > 1280 || !ip[7] || (ip[6] != 6 && ip[6] != 17) ||
          ip.size() < (ip[6] == 6 ? 60u : 48u)) return Status::bad_frame;
      const uint8_t dst = address_[5];
      if (dst != 1 && dst != 7) return Status::filtered;
      const auto src = static_cast<uint8_t>(8-dst);
      std::array<uint8_t,16> expected{0xfe,0x80};
      expected.back() = src;
      if (!matches(frame.subspan(10),Mac{2,0,0,0,0,src}) ||
          !std::equal(expected.begin(),expected.end(),ip.begin()+8)) return Status::filtered;
      expected.back() = dst;
      if (!std::equal(expected.begin(),expected.end(),ip.begin()+24)) return Status::filtered;
    } else if (frame[46] != 253) return Status::bad_frame;
    rtw89::radiotap::append_rx_wire(frame,dbm,channel_,out.wire);
    if (out.wire.empty()) return Status::bad_frame;
    return out;
  }
  const auto fit = awdl::awdl_tlv_fit(frame.data(),frame.size());
  if (!fit.has_version || fit.left) return Status::bad_frame;
  awdl_sched::PeerSyncInfo sync{};
  bool invalid_sequence = false;
  if (awdl_sched::peerSyncFromAction(frame.data(),frame.size(),&sync,&invalid_sequence)) {
    auto& schedule = out.schedule.emplace();
    std::copy_n(sync.channels,schedule.size(),schedule.begin());
  } else if (invalid_sequence) return Status::bad_frame;
  // Only reuse the daemon's wire encoder. No BE descriptor or rate conversion.
  rtw89::radiotap::append_rx_wire(frame,dbm,channel_,out.wire);
  if (out.wire.empty()) return Status::bad_frame;
  return out;
}
} // namespace axlab::link
