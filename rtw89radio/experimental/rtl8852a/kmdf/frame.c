// SPDX-License-Identifier: GPL-2.0-only
#include "frame.h"

static uint32_t Read32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t Read64(const uint8_t *p)
{
    return Read32(p) | ((uint64_t)Read32(p + 4) << 32);
}

int AxDecodeRequest(const uint8_t *input, size_t count, uint64_t generation,
                    uint64_t previous, AxCommand *out)
{
    uint32_t offset, length;
    if (!out) return 0;
    out->offset = out->length = 0;
    out->opcode = 0;
    if (!input || count != 32 || !generation || previous == UINT64_MAX ||
        input[0] != 'A' || input[1] != 'X' || input[2] != '4' || input[3] != 'H' ||
        input[4] != 1 || input[6] || input[7] ||
        Read64(input + 8) != generation || Read64(input + 16) != previous + 1)
        return 0;

    offset = Read32(input + 24);
    length = Read32(input + 28);
    switch (input[5]) {
    case 1:
        if (!length || length > UINT16_MAX || offset > UINT32_MAX - (length - 1))
            return 0;
        break;
    case 2:
    case 3:
        if (offset || length) return 0;
        break;
    default:
        return 0;
    }
    out->opcode = input[5];
    out->offset = offset;
    out->length = length;
    return 1;
}
