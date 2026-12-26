// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "queue_plan.h"

#ifdef __cplusplus
extern "C" {
#endif

// Serialized lab input. Each pointer refers to a distinct host-side array.
// No user pointers, DMA mappings or physical addresses.
typedef struct AxRxTicket {
    const AxPool *pool; // local identity only, never included in a wire frame
    uint64_t epoch, session, sequence;
    unsigned queue, index;
    uint32_t info;
} AxRxTicket;

typedef struct AxRxPath {
    AxRxTicket pending;
    uint64_t last, copied;
} AxRxPath;

int AxRxStage(AxRxPath *path, const AxPool *pool, AxRxTicket ticket,
              const uint8_t *bd, size_t bdSize, const uint8_t *packet, size_t size,
              uint8_t *shadow, size_t capacity);
int AxRxTake(AxRxPath *path, const AxPool *pool, AxRxTicket ticket,
             uint8_t *shadow, size_t capacity, uint8_t *output, size_t size);

#ifdef __cplusplus
}
#endif
