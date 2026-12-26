// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "pnp.h"

#ifdef __cplusplus
extern "C" {
#endif

// Lab policy, not hardware alignment discovered on a physical card.
#define AX_LAB_ALIGNMENT 64u
typedef enum AxOrigin { AxUnknownAddress, AxLogical, AxCpuVirtual, AxPfn } AxOrigin;
typedef struct AxMapping {
    AxOrigin origin;
    uint64_t logical, length;
    uint64_t cpuToken; // opaque fixture identity, never dereferenced or converted
    int contiguous;
} AxMapping;

typedef enum AxBufferState {
    AxVacant, AxParked, AxAwaitIdle, AxAvailable, AxInFlight, AxQuarantine, AxRingOwned
} AxBufferState;

typedef struct AxTransfer {
    uint64_t epoch, generation, request;
} AxTransfer;

// Zero-initialized, serialized by the same lock as the 4K lifecycle.
// The mapping contains copied evidence only. No WDF object or memory access.
typedef struct AxPool {
    AxLifecycle life;
    AxMapping mapping;
    AxBufferState state;
    uint64_t epoch;
    AxTransfer current;
    unsigned ringDepth; // exclusive offline bank, incompatible with single RX mode
} AxPool;

int AxPoolPrepare(AxPool *p, const AxResources *r, const AxMapping *mapping);
int AxPoolEnter(AxPool *p);
int AxPoolIdle(AxPool *p, uint64_t epoch, int confirmed);
uint64_t AxPoolOpen(AxPool *p, const void *file);
AxResult AxPoolDispatch(AxPool *p, const void *file, uint64_t generation,
                        uint32_t code, int cancelled, const uint8_t *input,
                        size_t length, uint8_t *output, size_t space);
int AxPoolComplete(AxPool *p, AxTransfer ticket);
int AxPoolCleanup(AxPool *p, const void *file, uint64_t generation);
int AxPoolExit(AxPool *p, int finalExit);
int AxPoolRelease(AxPool *p);
void AxPoolRemove(AxPool *p);

#ifdef __cplusplus
}
#endif
