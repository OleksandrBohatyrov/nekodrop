// SPDX-License-Identifier: GPL-2.0-only
// Payload layout follows the existing rings.cpp Bank. Descriptor pages are
// a synthetic extension, not a hardware BD RAM or register configuration.
#include "queue_plan.h"

enum { TxCount = 13, QueueCount = 15, TxStride = 128, RxStride = 11520,
       RxBytes = 11498, BdBytes = 8, Alignment = 128 };

static uint32_t Payload(unsigned depth)
{
    return depth * (TxCount * TxStride + 2 * RxStride);
}

static uint32_t TableStride(unsigned depth)
{
    return ((depth * BdBytes + Alignment - 1) / Alignment) * Alignment;
}

uint32_t AxRingBytes(unsigned depth)
{
    if (depth < 2 || depth > 256) return 0;
    return Payload(depth) + QueueCount * TableStride(depth);
}

uint32_t AxRingSlot(unsigned depth, unsigned queue, unsigned index)
{
    if (!AxRingBytes(depth) || queue >= QueueCount || index >= depth) return 0;
    return Payload(depth) + queue * TableStride(depth) + index * BdBytes;
}

int AxRingBind(AxPool *p, const void *file, uint64_t generation, unsigned depth)
{
    const AxSession *s = &p->life.session;
    uint32_t bytes = AxRingBytes(depth);
    if (!bytes || p->state != AxAvailable || p->life.phase != AxWorking ||
        !file || file != s->owner || !generation || generation != s->generation ||
        s->pending || s->revoked || p->mapping.logical % Alignment ||
        bytes > p->mapping.length || bytes > s->capacity) return 0;
    p->ringDepth = depth;
    p->state = AxRingOwned;
    return 1;
}

int AxRingCheck(const AxPool *p, unsigned queue, unsigned index,
                const uint8_t *bd, size_t length, uint32_t *descriptorOffset)
{
    unsigned depth = p->ringDepth;
    uint32_t offset, bytes, address, table;
    if (p->state != AxRingOwned || !AxRingBytes(depth) || !bd || !descriptorOffset ||
        length != BdBytes || queue >= QueueCount || index >= depth || bd[2]) return 0;

    bytes = bd[0] | ((uint32_t)bd[1] << 8);
    address = bd[4] | ((uint32_t)bd[5] << 8) | ((uint32_t)bd[6] << 16) |
              ((uint32_t)bd[7] << 24);
    if (queue < TxCount) {
        if (!bytes || bytes > TxStride || bd[3] != 0x40) return 0;
        offset = (queue * depth + index) * TxStride;
    } else {
        if (bytes != RxBytes || bd[3]) return 0;
        offset = TxCount * depth * TxStride + ((queue - TxCount) * depth + index) * RxStride;
    }
    table = AxRingSlot(depth, queue, index);
    if (address != p->mapping.logical + offset || offset + bytes > Payload(depth) ||
        table + BdBytes > p->mapping.length) return 0;
    *descriptorOffset = table;
    return 1;
}

int AxRingStop(AxPool *p, int drained, int stopped)
{
    if (p->state != AxRingOwned) return 0;
    if (drained != 1 || stopped != 1) {
        AxRevoke(&p->life.session);
        p->state = AxQuarantine;
        return 0;
    }
    p->ringDepth = 0;
    p->state = AxAvailable;
    return AxPoolExit(p, 0);
}
