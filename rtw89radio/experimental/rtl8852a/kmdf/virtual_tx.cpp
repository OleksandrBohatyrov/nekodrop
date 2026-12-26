// SPDX-License-Identifier: GPL-2.0-only
#include "completion_bridge.h"

namespace axlab::rings {
// Exclusive, serialized test sender. No frame leaves before both synthetic events.
std::optional<std::vector<uint8_t>> CompletionBridge::loopback(
    unsigned source, std::span<const uint8_t> frame, std::optional<Outcome> outcome) {
  if (outcome && static_cast<unsigned>(*outcome) > static_cast<unsigned>(Outcome::macid_drop))
    return {};
  auto work = stage_frame(source,frame);
  if (!work) return {};
  return finish_frame(*work,outcome);
}

std::optional<Work> CompletionBridge::stage_frame(unsigned source, std::span<const uint8_t> frame) {
  if (!active() || submitted_ != counts().released || irq_.count ||
      !AxTxEnvelope(source,frame.data(),frame.size())) return {};
  const auto size = static_cast<uint32_t>(frame.size());
  auto submission = submit(0,Tx{size,0x35,static_cast<uint32_t>(submitted_ & 4095),0x104,0,0});
  auto w = std::get_if<Work>(&submission);
  if (!w) return {};
  const AxNotice n{epoch_,session_,w->ticket.generation,static_cast<unsigned>(w->ticket.queue),
                   w->ticket.index,w->page,AxReturnBd,{}};
  if (!AxTxStage(&pool_,pageCount_,&n,shadow_.data(),shadow_.size(),frame.data(),size)) {
    fault();
    return {};
  }
  return *w;
}

std::optional<std::vector<uint8_t>> CompletionBridge::finish_frame(
    const Work& work, std::optional<Outcome> outcome) {
  if (!current(work)) return {};
  const auto before = counts();
  const auto* w = &work;
  const auto size = shadow_[w->offset+8] | ((shadow_[w->offset+9] & 63u) << 8);
  if (!size || size > 2048) {
    fault();
    return {};
  }
  const auto first = shadow_.begin()+w->offset+128;
  std::vector<uint8_t> owned(first,first+size);
  if (!outcome) {
    timeout(*w);
    fault();
    return {};
  }
  const std::array<uint8_t,4> report{0x35,static_cast<uint8_t>(static_cast<unsigned>(*outcome)<<5),
                                     static_cast<uint8_t>(w->page),static_cast<uint8_t>(w->page>>8)};
  const auto bd = [&]{ return notify(*w,AxReturnBd); };
  const auto rpp = [&]{ return notify(*w,AxReport,report); };
  if (!(submitted_%2 ? bd() && rpp() : rpp() && bd()) || service(2) != 2 ||
      counts().released != before.released+1 || current(*w)) {
    fault();
    return {};
  }
  if (counts().reports[0] != before.reports[0]+1) return {};
  return owned;
}
} // namespace axlab::rings
