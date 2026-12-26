// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

// Serialized by the caller's device lock. Local identities never cross an ABI.
typedef enum AxFlow { AxSending, AxReceiving } AxFlow;
typedef struct AxDuplex {
    const AxPool *pool;
    uint64_t epoch, session, generation, serial, pending[2];
    int draining;
} AxDuplex;

typedef struct AxLease {
    const AxDuplex *device;
    uint64_t generation, serial;
    AxFlow flow;
} AxLease;

int AxDuplexBind(AxDuplex *d, const AxPool *pool);
int AxDuplexBegin(AxDuplex *d, uint64_t generation, AxFlow flow, AxLease *lease);
int AxDuplexCurrent(const AxDuplex *d, AxLease lease);
int AxDuplexDrain(AxDuplex *d, uint64_t generation);
int AxDuplexDetach(AxDuplex *d);
#ifdef __cplusplus
}
#endif
