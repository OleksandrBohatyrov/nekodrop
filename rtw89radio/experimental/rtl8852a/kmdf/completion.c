// SPDX-License-Identifier: GPL-2.0-only
#include "completion.h"

uint32_t AxWdBytes(unsigned depth, unsigned pages)
{
    uint32_t rings = AxRingBytes(depth);
    if (!rings || !pages || pages > 512) return 0;
    return rings + 12u * pages * (128u + 2048u);
}

static uint32_t Word(const uint8_t *b)
{
    return b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int Current(const AxPool *pool, const AxNotice *n)
{
    return pool->state == AxRingOwned && pool->epoch == n->epoch &&
           pool->life.session.generation == n->session && n->sequence &&
           n->channel < 12 && n->index < pool->ringDepth;
}

int AxWdCheck(const AxPool *pool, unsigned pages, const AxNotice *n,
              const uint8_t bd[8], const uint8_t wd[64], uint32_t *offset)
{
    uint32_t bytes = AxWdBytes(pool->ringDepth, pages);
    uint32_t length, slot;
    uint64_t address;
    if (!bytes || bytes > pool->mapping.length || !Current(pool,n) ||
        n->page >= pages || !bd || !wd || !offset) return 0;
    slot = AxRingBytes(pool->ringDepth) + (n->channel * pages + n->page) * 2176u;
    address = pool->mapping.logical + slot;
    length = Word(wd + 8) & 0x3fffu;
    if (Word(bd) != 0x40000040u || Word(bd + 4) != address ||
        (wd[2] & 15u) != n->channel || Word(wd + 48) != (0x8000u | n->page) ||
        !length || length > 2048 || Word(wd + 56) != (0x80010000u | length) ||
        Word(wd + 60) != address + 128) return 0;
    *offset = slot;
    return 1;
}

int AxIrqPost(AxIrq *irq, const AxPool *pool, const AxNotice *n)
{
    if (!Current(pool,n) || irq->overflow ||
        (n->kind != AxReturnBd && n->kind != AxReport)) return 0;
    if (irq->count == AxIrqLimit) {
        irq->overflow = 1;
        return 0;
    }
    irq->events[(irq->head + irq->count) % AxIrqLimit] = *n;
    ++irq->count;
    if (!irq->masked) {
        irq->masked = 1;
        ++irq->wakeups;
    }
    return 1;
}

int AxIrqTake(AxIrq *irq, const AxPool *pool, AxNotice *n)
{
    if (!irq->count || irq->overflow || !Current(pool,&irq->events[irq->head])) return 0;
    *n = irq->events[irq->head];
    irq->head = (irq->head + 1) % AxIrqLimit;
    if (!--irq->count) irq->masked = 0;
    return 1;
}
