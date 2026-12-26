// SPDX-License-Identifier: GPL-2.0-only
#include "completion.h"

static int Peer(unsigned id)
{
    return id == 1 || id == 7 || id == 8;
}

// Only the unfragmented envelopes emitted by the private OWL fixtures.
int AxTxEnvelope(unsigned source, const uint8_t *f, size_t size)
{
    static const uint8_t action[] = {127,0,0x17,0xf2,8,0x10};
    static const uint8_t data[] = {0xaa,0xaa,3,0,0x17,0xf2,8,0,3,4};
    size_t i;
    if (!Peer(source) || !f || size < 40 || size > 2048 || f[1] || (f[22] & 15) ||
        f[10] != 2 || f[11] || f[12] || f[13] || f[14] || f[15] != source ||
        f[16] || f[17] != 0x25 || f[18] || f[19] != 0xff || f[20] != 0x94 || f[21] != 0x73)
        return 0;
    if (f[0] == 0xd0) {
        for (i = 4; i < 10; ++i) if (f[i] != 0xff) return 0;
        for (i = 0; i < sizeof(action); ++i) if (f[24+i] != action[i]) return 0;
        return 1;
    }
    if (f[0] != 8 || size < 80 || f[36] || f[37] || f[38] != 0x86 || f[39] != 0xdd ||
        (f[40] >> 4) != 6 || size - 80 != ((size_t)f[44] << 8) + f[45]) return 0;
    for (i = 0; i < sizeof(data); ++i) if (f[24+i] != data[i]) return 0;
    if (f[4] == 0x33 && f[5] == 0x33 && f[64] == 0xff) {
        for (i = 0; i < 4; ++i) if (f[6+i] != f[76+i]) return 0;
        return 1;
    }
    return f[4] == 2 && !f[5] && !f[6] && !f[7] && !f[8] && Peer(f[9]) &&
           f[9] != source && f[64] != 0xff;
}

// Serialized shadow memory only. Recompute the page location before dereferencing.
int AxTxStage(const AxPool *pool, unsigned pages, const AxNotice *n,
              uint8_t *shadow, size_t capacity, const uint8_t *frame, size_t size)
{
    uint32_t bytes, bd, wd, checked;
    size_t i;
    if (!pool || !n || !shadow || !frame || !size || size > 2048) return 0;
    bytes = AxWdBytes(pool->ringDepth,pages);
    if (!bytes || bytes > capacity || n->channel >= 12 || n->page >= pages) return 0;
    bd = AxRingSlot(pool->ringDepth,n->channel,n->index);
    wd = AxRingBytes(pool->ringDepth) + (n->channel * pages + n->page) * 2176u;
    if (!bd || !AxWdCheck(pool,pages,n,shadow+bd,shadow+wd,&checked) || checked != wd ||
        size != (shadow[wd+8] | ((size_t)(shadow[wd+9] & 63) << 8))) return 0;
    for (i = 0; i < size; ++i) shadow[wd+128+i] = frame[i];
    return 1;
}
