// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "frame.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AX_CONTROL 0x8001e004u
#define AX_BYTES 32u

// One zero-initialized context per device. Serialize all access externally.
// owner is a trusted file identity, never a field from a message.
typedef struct AxSession {
    const void *owner;
    uint64_t generation, previous, pending;
    uint32_t capacity;
    int ready, revoked;
} AxSession;

typedef enum AxResult {
    AxAccepted, AxDenied, AxInvalid, AxCancelled
} AxResult;

uint64_t AxBind(AxSession *s, const void *file, uint32_t capacity);
int AxCleanup(AxSession *s, const void *file, uint64_t generation);
void AxRevoke(AxSession *s);
int AxArrival(AxSession *s, uint64_t generation, uint64_t requestId);
AxResult AxDispatch(AxSession *s, const void *file, uint64_t generation,
                    uint32_t code, int cancelled, const uint8_t *input,
                    size_t length, uint8_t *output, size_t space);

#ifdef __cplusplus
}
#endif
