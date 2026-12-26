// SPDX-License-Identifier: GPL-2.0-only
#include "common.h"

static int ValidMapping(const AxMapping *m, uint32_t capacity)
{
    const uint64_t limit = UINT64_C(1) << 32;
    return m && m->origin == AxLogical && m->cpuToken && m->contiguous == 1 &&
           m->length == capacity && m->logical < limit &&
           m->length <= limit - m->logical && m->logical % AX_LAB_ALIGNMENT == 0;
}

static int Quarantine(AxPool *p)
{
    AxRevoke(&p->life.session);
    p->state = AxQuarantine; // retain evidence and any outstanding ticket
    return 0;
}

int AxPoolPrepare(AxPool *p, const AxResources *r, const AxMapping *mapping)
{
    if (p->state != AxVacant) return Quarantine(p);
    if (!AxPrepare(&p->life, r)) return 0;
    if (!ValidMapping(mapping, p->life.capacity)) {
        AxRelease(&p->life);
        return 0;
    }
    p->mapping = *mapping;
    p->state = AxParked;
    return 1;
}

int AxPoolEnter(AxPool *p)
{
    if (p->state != AxParked || p->epoch == UINT64_MAX || !AxEnterD0(&p->life))
        return Quarantine(p);
    ++p->epoch;
    p->state = AxAwaitIdle;
    return 1;
}

int AxPoolIdle(AxPool *p, uint64_t epoch, int confirmed)
{
    if (p->state != AxAwaitIdle || epoch != p->epoch) return 0;
    if (confirmed != 1) return Quarantine(p);
    p->state = AxAvailable;
    return 1;
}

uint64_t AxPoolOpen(AxPool *p, const void *file)
{
    return p->state == AxAvailable ? AxOpenD0(&p->life, file) : 0;
}

AxResult AxPoolDispatch(AxPool *p, const void *file, uint64_t generation,
                        uint32_t code, int cancelled, const uint8_t *input,
                        size_t length, uint8_t *output, size_t space)
{
    AxSession *s = &p->life.session;
    AxResult result;
    if (p->state != AxAvailable && p->state != AxInFlight) return AxDenied;
    result = AxDispatch(s, file, generation, code, cancelled, input, length, output, space);
    if (result != AxAccepted) return result;
    if (p->state == AxInFlight && !s->owner) {
        // Protocol close cancelled the session, not the device's ownership.
        Quarantine(p);
        output[6] = 4;
    } else if (p->state == AxAvailable && s->pending && !s->ready) {
        p->current.epoch = p->epoch;
        p->current.generation = generation;
        p->current.request = s->pending;
        p->state = AxInFlight;
    }
    return result;
}

int AxPoolComplete(AxPool *p, AxTransfer t)
{
    AxTransfer empty = {0};
    if (p->state != AxInFlight || t.epoch != p->current.epoch ||
        t.generation != p->current.generation || t.request != p->current.request)
        return 0;
    if (!AxArrival(&p->life.session, t.generation, t.request)) return Quarantine(p);
    p->current = empty;
    p->state = AxAvailable;
    return 1;
}

int AxPoolCleanup(AxPool *p, const void *file, uint64_t generation)
{
    if (!AxCleanup(&p->life.session, file, generation)) return 0;
    if (p->state == AxInFlight || p->state == AxRingOwned) return Quarantine(p);
    return 1;
}

int AxPoolExit(AxPool *p, int finalExit)
{
    if (p->life.phase == AxRemoved) return p->state != AxQuarantine;
    if (p->state != AxAvailable) return Quarantine(p);
    if (!AxLeaveD0(&p->life, finalExit)) return Quarantine(p);
    p->state = AxParked;
    return 1;
}

int AxPoolRelease(AxPool *p)
{
    AxMapping empty = {0};
    if (p->state != AxParked && p->state != AxVacant) return Quarantine(p);
    if (!AxRelease(&p->life)) return Quarantine(p);
    p->mapping = empty;
    p->state = AxVacant;
    return 1;
}

void AxPoolRemove(AxPool *p)
{
    AxRemove(&p->life);
    if (p->state != AxVacant) Quarantine(p);
}
