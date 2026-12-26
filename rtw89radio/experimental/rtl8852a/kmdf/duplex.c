// SPDX-License-Identifier: GPL-2.0-only
#include "duplex.h"

static int Live(const AxDuplex *d, uint64_t generation)
{
    const AxPool *p = d->pool;
    return p && generation && generation == d->generation && p->state == AxRingOwned &&
           p->life.phase == AxWorking && p->life.session.owner && !p->life.session.revoked &&
           p->epoch == d->epoch && p->life.session.generation == d->session;
}

int AxDuplexBind(AxDuplex *d, const AxPool *pool)
{
    AxDuplex next = {0};
    if (!pool || d->pool || d->generation == UINT64_MAX) return 0;
    next.pool = pool;
    next.epoch = pool->epoch;
    next.session = pool->life.session.generation;
    next.generation = d->generation + 1;
    if (!Live(&next,next.generation)) return 0;
    *d = next;
    return 1;
}

int AxDuplexBegin(AxDuplex *d, uint64_t generation, AxFlow flow, AxLease *lease)
{
    if (!lease || (flow != AxSending && flow != AxReceiving) || !Live(d,generation) ||
        d->draining || d->pending[flow] || d->serial == UINT64_MAX) return 0;
    lease->device = d;
    lease->generation = generation;
    lease->flow = flow;
    lease->serial = ++d->serial;
    d->pending[flow] = lease->serial;
    return 1;
}

int AxDuplexCurrent(const AxDuplex *d, AxLease lease)
{
    return lease.device == d && lease.serial && Live(d,lease.generation) &&
           (lease.flow == AxSending || lease.flow == AxReceiving) &&
           d->pending[lease.flow] == lease.serial;
}

int AxDuplexDrain(AxDuplex *d, uint64_t generation)
{
    if (!Live(d,generation)) return 0;
    d->draining = 1;
    return 1;
}

int AxDuplexDetach(AxDuplex *d)
{
    if (!d->pool || !d->draining || d->pending[0] || d->pending[1] ||
        d->pool->state != AxVacant || d->pool->life.phase != AxEmpty) return 0;
    d->pool = 0;
    return 1;
}
