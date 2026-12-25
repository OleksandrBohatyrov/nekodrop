// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Decoded fields only. Never copy a native structure across the boundary.
typedef struct AxCommand {
    uint32_t offset;
    uint32_t length;
    uint8_t opcode;
} AxCommand;

// Input is a stable local copy. No user pointer handling or state mutation.
// On failure the output is cleared. The caller owns session authorization.
int AxDecodeRequest(const uint8_t *input, size_t count, uint64_t generation,
                    uint64_t previous, AxCommand *out);

#ifdef __cplusplus
}
#endif
