// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

// Trusted serialized lab calls only. No queue management via IOCTL.
uint32_t AxRingBytes(unsigned depth);
uint32_t AxRingSlot(unsigned depth, unsigned queue, unsigned index);
int AxRingBind(AxPool *p, const void *file, uint64_t generation, unsigned depth);
int AxRingCheck(const AxPool *p, unsigned queue, unsigned index,
                const uint8_t *bd, size_t length, uint32_t *descriptorOffset);
int AxRingStop(AxPool *p, int drained, int stopped);

#ifdef __cplusplus
}
#endif
