// SPDX-License-Identifier: GPL-2.0-only
#include "pnp.h"

// Bounded list of synthetic memory BARs. Require explicit provenance on
// both sides, never select by resource order or largest allocation.
static int ValidList(const AxWindow *list, size_t count)
{
    size_t i, j;
    for (i = 0; i < count; ++i) {
        const AxWindow *w = &list[i];
        if (w->bar > 5 || !w->bytes || w->bytes - 1 > UINT64_MAX - w->base)
            return 0;
        for (j = 0; j < i; ++j) {
            const AxWindow *v = &list[j];
            if (v->bar == w->bar ||
                (v->base <= w->base + (w->bytes - 1) &&
                 w->base <= v->base + (v->bytes - 1))) return 0;
        }
    }
    return 1;
}

static uint64_t WindowSize(const AxResources *r)
{
    size_t i;
    uint64_t bytes = 0;
    if (!r || !r->capacity || !r->raw || !r->translated ||
        !r->rawCount || r->rawCount > 6 || r->rawCount != r->translatedCount ||
        !ValidList(r->raw, r->rawCount) || !ValidList(r->translated, r->translatedCount))
        return 0;
    for (i = 0; i < r->rawCount; ++i) {
        const AxWindow *raw = &r->raw[i], *mapped = &r->translated[i];
        if (raw->bar != mapped->bar || raw->bytes != mapped->bytes) return 0;
        if (raw->bar == 2) {
            if ((raw->base | mapped->base) & 3u) return 0;
            bytes = raw->bytes;
        }
    }
    // Covers only the existing 4G stop model.
    return bytes >= 0x1320 && bytes <= UINT32_MAX ? bytes : 0;
}

static void Forget(AxLifecycle *d)
{
    AxCleanup(&d->session, d->session.owner, d->session.generation);
    d->capacity = 0;
    d->windowBytes = 0;
}

static int Fault(AxLifecycle *d)
{
    Forget(d);
    AxRevoke(&d->session);
    if (d->phase != AxRemoved) d->phase = AxFaulted;
    return 0;
}

int AxPrepare(AxLifecycle *d, const AxResources *resources)
{
    uint64_t bytes;
    if (d->phase != AxEmpty) return Fault(d);
    bytes = WindowSize(resources);
    if (!bytes) {
        d->phase = AxPrepareFailed;
        return 0;
    }
    d->windowBytes = bytes;
    d->capacity = resources->capacity;
    d->phase = AxPrepared;
    return 1;
}

int AxEnterD0(AxLifecycle *d)
{
    if (d->phase != AxPrepared && d->phase != AxSuspended) return Fault(d);
    d->phase = AxWorking;
    return 1;
}

int AxLeaveD0(AxLifecycle *d, int finalExit)
{
    if (d->phase == AxRemoved) return 1; // late teardown, never revive
    if (d->phase != AxWorking) return Fault(d);
    AxCleanup(&d->session, d->session.owner, d->session.generation);
    d->phase = finalExit ? AxFinalExit : AxSuspended;
    return 1;
}

int AxRelease(AxLifecycle *d)
{
    if (d->phase == AxWorking || d->phase == AxFaulted) return Fault(d);
    Forget(d);
    if (d->phase != AxRemoved) d->phase = AxEmpty;
    return 1;
}

void AxRemove(AxLifecycle *d)
{
    Forget(d);
    AxRevoke(&d->session);
    d->phase = AxRemoved;
}

uint64_t AxOpenD0(AxLifecycle *d, const void *file)
{
    if (d->phase != AxWorking) return 0;
    return AxBind(&d->session, file, d->capacity);
}
