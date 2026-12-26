// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "queue_plan.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { AxIrqLimit = 16, AxReturnBd = 1, AxReport = 2 };
typedef struct AxNotice {
    uint64_t epoch, session, sequence;
    unsigned channel, index, page, kind;
    uint8_t report[4];
} AxNotice;

// A serialized model. No interrupt register, acknowledgement or DPC scheduling.
typedef struct AxIrq {
    AxNotice events[AxIrqLimit];
    unsigned head, count, wakeups;
    int masked, overflow;
} AxIrq;

uint32_t AxWdBytes(unsigned depth, unsigned pages);
int AxWdCheck(const AxPool *pool, unsigned pages, const AxNotice *n,
              const uint8_t bd[8], const uint8_t wd[64], uint32_t *offset);
int AxIrqPost(AxIrq *irq, const AxPool *pool, const AxNotice *n);
int AxIrqTake(AxIrq *irq, const AxPool *pool, AxNotice *n);
int AxTxEnvelope(unsigned source, const uint8_t *frame, size_t size);
int AxTxStage(const AxPool *pool, unsigned pages, const AxNotice *n,
              uint8_t *shadow, size_t capacity, const uint8_t *frame, size_t size);

#ifdef __cplusplus
}
#endif
