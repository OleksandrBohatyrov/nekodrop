// SPDX-License-Identifier: GPL-2.0-only
#include "rx_path.h"

static int Locate(const AxPool *pool, AxRxTicket t, size_t capacity, size_t size,
                  uint32_t *table, uint32_t *slot)
{
    uint32_t total = AxRingBytes(pool->ringDepth);
    if (!total || pool != t.pool || pool->state != AxRingOwned || pool->life.phase != AxWorking ||
        !pool->life.session.owner || pool->epoch != t.epoch ||
        pool->life.session.generation != t.session || !t.sequence || t.queue != 13 ||
        t.index >= pool->ringDepth || capacity != total || total > pool->mapping.length ||
        size < 16 || size > 11494 || (t.info & 0xe000c000u) != 0xc000u ||
        (t.info & 0x3fffu) != size + 4) return 0;
    *table = AxRingSlot(pool->ringDepth,t.queue,t.index);
    *slot = 13u * pool->ringDepth * 128u + t.index * 11520u;
    return *table && *table + 8 <= total && *slot + 11498 <= *table;
}

int AxRxStage(AxRxPath *path, const AxPool *pool, AxRxTicket ticket,
              const uint8_t *bd, size_t bdSize, const uint8_t *packet, size_t size,
              uint8_t *shadow, size_t capacity)
{
    uint32_t table, slot, checked;
    size_t i;
    if (!shadow || !packet || path->pending.sequence || ticket.sequence <= path->last ||
        !Locate(pool,ticket,capacity,size,&table,&slot) ||
        !AxRingCheck(pool,ticket.queue,ticket.index,bd,bdSize,&checked) ||
        checked != table) return 0;
    for (i=0; i<8; ++i) shadow[table+i] = bd[i];
    for (i=0; i<4; ++i) shadow[slot+i] = (uint8_t)(ticket.info >> (8*i));
    for (i=0; i<size; ++i) shadow[slot+4+i] = packet[i];
    path->pending = ticket;
    path->last = ticket.sequence;
    return 1;
}

int AxRxTake(AxRxPath *path, const AxPool *pool, AxRxTicket ticket,
             uint8_t *shadow, size_t capacity, uint8_t *output, size_t size)
{
    uint32_t table, slot, checked;
    size_t i;
    AxRxTicket empty = {0};
    const AxRxTicket *p = &path->pending;
    if (!shadow || !output || p->pool != pool || p->sequence != ticket.sequence ||
        p->epoch != ticket.epoch || p->session != ticket.session ||
        p->index != ticket.index || p->queue != ticket.queue || p->info != ticket.info ||
        !Locate(pool,ticket,capacity,size,&table,&slot) ||
        !AxRingCheck(pool,ticket.queue,ticket.index,shadow+table,8,&checked) ||
        checked != table) return 0;
    for (i=0; i<4; ++i)
        if (shadow[slot+i] != (uint8_t)(ticket.info >> (8*i))) return 0;
    for (i=0; i<size; ++i) output[i] = shadow[slot+4+i];
    for (i=0; i<size+4; ++i) shadow[slot+i] = 0;
    for (i=0; i<8; ++i) shadow[table+i] = 0;
    path->pending = empty;
    ++path->copied;
    return 1;
}
