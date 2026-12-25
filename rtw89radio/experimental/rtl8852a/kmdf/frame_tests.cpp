// SPDX-License-Identifier: GPL-2.0-only
#include "frame.h"
#include "../channel.h"
#include <cstdio>
#include <cstdlib>

using namespace axlab;
using namespace axlab::channel;
using namespace axlab::transport;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
  std::exit(1); } } while (false)

namespace {
constexpr std::array windows{Window{2,0x10000,0x1320,true}};
constexpr Resources good{lenovo,17,windows,{Origin::device_logical,0xffff0000,65536}};

void compare(const Frame& frame) {
  Lab lab;
  Owner owner(lab,good);
  Endpoint endpoint(owner,17);
  AxCommand result{1,1,1};
  const bool decoded = AxDecodeRequest(frame.data(),frame.size(),1,0,&result) != 0;
  // Even a well-formed but out-of-buffer request gets a rejection frame.
  CHECK(decoded == endpoint.dispatch(frame).has_value());
  if (!decoded) CHECK(!result.opcode && !result.offset && !result.length);
}
} // namespace

int main() {
  Lab lab;
  Owner owner(lab,good);
  Endpoint endpoint(owner,17);
  Client client(endpoint.generation());
  uint64_t previous = 0;
  for (auto op : {Op::receive, Op::poll, Op::close}) {
    const unsigned offset = op == Op::receive ? 0x1234 : 0;
    const unsigned length = op == Op::receive ? 0x5678 : 0;
    auto frame = client.request(op,offset,length).value();
    AxCommand cmd{};
    CHECK(AxDecodeRequest(frame.data(),32,1,previous,&cmd));
    CHECK(cmd.opcode == static_cast<uint8_t>(op) && cmd.offset == offset && cmd.length == length);
    const auto reply = endpoint.dispatch(frame).value();
    CHECK(!AxDecodeRequest(reply.data(),32,1,previous,&cmd));
    CHECK(client.accept(reply));
    ++previous;
    CHECK(!AxDecodeRequest(frame.data(),32,1,previous,&cmd));
    frame[16] = 1; // fresh endpoint for each comparison
    compare(frame);
    for (unsigned bit = 0; bit < 256; ++bit) {
      auto changed = frame;
      changed[bit/8] ^= static_cast<uint8_t>(1u << (bit%8));
      compare(changed);
    }
  }
  CHECK(client.closed() && !owner.retained());
  Client wide(UINT64_MAX);
  auto frame = wide.request(Op::receive,UINT32_MAX,1).value();
  AxCommand result{};
  CHECK(!AxDecodeRequest(nullptr,32,1,0,&result));
  CHECK(!AxDecodeRequest(frame.data(),32,UINT64_MAX,0,nullptr));
  for (unsigned size = 0; size < 32; ++size)
    CHECK(!AxDecodeRequest(frame.data(),size,UINT64_MAX,0,&result));
  CHECK(!AxDecodeRequest(frame.data(),SIZE_MAX,UINT64_MAX,0,&result));
  CHECK(!AxDecodeRequest(frame.data(),32,0,0,&result));
  CHECK(AxDecodeRequest(frame.data(),32,UINT64_MAX,0,&result));
  CHECK(result.offset == UINT32_MAX && result.length == 1);
  frame[28] = 2;
  CHECK(!AxDecodeRequest(frame.data(),32,UINT64_MAX,0,&result));
  frame[28] = 1;
  for (unsigned i = 16; i < 24; ++i) frame[i] = 255;
  CHECK(AxDecodeRequest(frame.data(),32,UINT64_MAX,UINT64_MAX-1,&result));
  for (unsigned i = 16; i < 24; ++i) frame[i] = 0;
  CHECK(!AxDecodeRequest(frame.data(),32,UINT64_MAX,UINT64_MAX,&result));
}
