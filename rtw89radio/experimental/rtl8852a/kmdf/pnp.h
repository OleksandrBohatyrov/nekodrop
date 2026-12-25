// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "session.h"

#ifdef __cplusplus
extern "C" {
#endif

// Trusted synthetic evidence only. No interpretation of OS resource lists.
typedef struct AxWindow {
    uint64_t base, bytes;
    unsigned bar;
} AxWindow;
typedef struct AxResources {
    const AxWindow *raw, *translated;
    size_t rawCount, translatedCount;
    uint32_t capacity; // synthetic RX pool size, independent of BAR length
} AxResources;

typedef enum AxPhase {
    AxEmpty, AxPrepared, AxWorking, AxSuspended, AxFinalExit,
    AxPrepareFailed, AxFaulted, AxRemoved
} AxPhase;

// Zero-initialize once per device. All transitions share the session lock.
typedef struct AxLifecycle {
    AxSession session;
    AxPhase phase;
    uint32_t capacity;
    uint64_t windowBytes;
} AxLifecycle;

int AxPrepare(AxLifecycle *d, const AxResources *resources);
int AxEnterD0(AxLifecycle *d);
int AxLeaveD0(AxLifecycle *d, int finalExit);
int AxRelease(AxLifecycle *d);
void AxRemove(AxLifecycle *d);
uint64_t AxOpenD0(AxLifecycle *d, const void *file);

#ifdef __cplusplus
}
#endif
