// SPDX-License-Identifier: GPL-2.0-only
#include "session.h"

static int Owns(const AxSession *s, const void *file, uint64_t generation)
{
    return file && file == s->owner && generation && generation == s->generation;
}

uint64_t AxBind(AxSession *s, const void *file, uint32_t capacity)
{
    if (!file || !capacity || s->owner || s->revoked || s->generation == UINT64_MAX)
        return 0;
    s->owner = file;
    s->capacity = capacity;
    return ++s->generation;
}

int AxCleanup(AxSession *s, const void *file, uint64_t generation)
{
    if (!Owns(s, file, generation)) return 0;
    s->owner = NULL;
    s->previous = s->pending = 0;
    s->ready = 0;
    s->capacity = 0;
    return 1;
}

void AxRevoke(AxSession *s)
{
    AxCleanup(s, s->owner, s->generation);
    s->revoked = 1;
}

int AxArrival(AxSession *s, uint64_t generation, uint64_t requestId)
{
    if (!s->owner || generation != s->generation || !requestId ||
        s->pending != requestId || s->ready) return 0;
    s->ready = 1;
    return 1;
}

AxResult AxDispatch(AxSession *s, const void *file, uint64_t generation,
                    uint32_t code, int cancelled, const uint8_t *input,
                    size_t length, uint8_t *output, size_t space)
{
    AxCommand cmd;
    uint8_t reply[AX_BYTES] = {0};
    unsigned i;
    if (code != AX_CONTROL || !Owns(s, file, generation)) return AxDenied;
    if (cancelled) return AxCancelled;
    if (!output || space != AX_BYTES ||
        !AxDecodeRequest(input, length, generation, s->previous, &cmd)) return AxInvalid;

    // Snapshot before writing. METHOD_BUFFERED may alias input and output.
    for (i = 0; i < 24; ++i) reply[i] = input[i];
    ++s->previous;
    reply[6] = 3; // valid request, rejected by session state
    if (cmd.opcode == 1) {
        if (!s->pending && cmd.offset < s->capacity && cmd.length <= s->capacity - cmd.offset) {
            s->pending = s->previous;
            reply[6] = 2;
        }
    } else if (cmd.opcode == 2) {
        if (s->pending) {
            reply[6] = 2;
            if (s->ready) {
                s->pending = 0;
                s->ready = 0;
                reply[6] = 1;
            }
        }
    } else if (cmd.opcode == 3) {
        AxCleanup(s, file, generation);
        reply[6] = 1;
    }
    for (i = 0; i < AX_BYTES; ++i) output[i] = reply[i];
    return AxAccepted;
}
