#ifndef NV2A_PUSH_STREAM_H
#define NV2A_PUSH_STREAM_H
#include <stdint.h>

/* Incremental physical-address push stream. GET is advanced only after the
 * word has been read and (for parameters) its method has returned. A bounded
 * poll preserves partial packets and CALL state; PUT is a snapshot, not an
 * assertion that the intervening bytes have been consumed. */
typedef struct Nv2aPushStream {
    uint32_t get, remaining, method, subchannel, noninc;
    uint32_t return_address;
    uint32_t jumps, backwards_jumps;
    int in_call, initialized, fault;
} Nv2aPushStream;
typedef int (*Nv2aPushRead)(void *, uint32_t, uint32_t *);
typedef void (*Nv2aPushMethod)(void *, uint32_t, uint32_t, uint32_t);

static uint32_t nv2a_push_run(Nv2aPushStream *s, uint32_t get, uint32_t put,
                             uint32_t memory_bytes, uint32_t budget,
                             void *context, Nv2aPushRead read_word,
                             Nv2aPushMethod method)
{
    if (!s->initialized || s->get != get) {
        *s = (Nv2aPushStream){0};
        s->get = get;
        s->initialized = 1;
    }
    if ((get & 3u) || (put & 3u) || get > memory_bytes || put > memory_bytes) {
        s->fault = 1;
        return s->get;
    }
    while (!s->fault && s->get != put && budget--) {
        uint32_t word, next = s->get + 4;
        if ((uint64_t)s->get + 4 > memory_bytes
                || !read_word(context, s->get, &word)) {
            s->fault = 1;
            break;
        }
        if (s->remaining) {
            method(context, s->subchannel, s->method, word);
            if (!s->noninc) s->method += 4;
            --s->remaining;
        } else if ((word & 0xE0000003u) == 0x20000000u || (word & 3u) == 1u) {
            next = (word & 3u) == 1u ? word & 0xFFFFFFFCu : word & 0x1FFFFFFFu;
            ++s->jumps;
            if (next < s->get) ++s->backwards_jumps;
        } else if ((word & 3u) == 2u) {
            if (s->in_call) { s->fault = 1; break; }
            s->return_address = next;
            s->in_call = 1;
            next = word & 0xFFFFFFFCu;
        } else if (word == 0x00020000u) {
            if (!s->in_call) { s->fault = 1; break; }
            s->in_call = 0;
            next = s->return_address;
        } else if ((word & 0xE0030003u) == 0
                || (word & 0xE0030003u) == 0x40000000u) {
            s->remaining = (word >> 18) & 0x7FFu;
            s->method = word & 0x1FFCu;
            s->subchannel = (word >> 13) & 7u;
            s->noninc = !!(word & 0x40000000u);
        } else {
            s->fault = 1;
            break;
        }
        if ((next & 3u) || next > memory_bytes) { s->fault = 1; break; }
        s->get = next;
    }
    return s->get;
}
#endif
