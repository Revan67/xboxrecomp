/* SPDX-License-Identifier: GPL-2.0-or-later
 * Diagnostic extended-stack transition planner, NOT live DSP execution.
 * Manufacturer DSP56300FM Rev.3 sections 4.3.2, 5.4.3, A.2.5:
 * SP is logical depth, SC counts resident 48-bit frames, EP points past spilled
 * frames; full/empty thresholds are 14/2. One frame occupies two data words.
 * This plans single/double operations on stable states only. It deliberately
 * does not choose SSH/SSL memory order, emulate exceptions/timing, or accept
 * task-switch writes to SC. No caller may mistake a plan for a completed op.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct DspStackPlan {
    uint32_t sp, sc, ep;
    unsigned transfers;
    bool spill;
    struct { uint32_t word; unsigned slot; } frame[2];
} DspStackPlan;

static inline bool dsp_stack_plan(uint32_t sp, uint32_t sc, uint32_t ep,
                                  uint32_t sz, unsigned count, bool push,
                                  DspStackPlan *out)
{
    if (!out || (count != 1 && count != 2) || sp > 0xffffff ||
        ep > 0xffffff || sz > 0xffffff || sc > 14 || sc > sp || sp > sz ||
        (sp > sc && sc < 2)) return false;
    DspStackPlan p = {0};
    p.spill = push;
    p.ep = ep;
    if (push) {
        if (count > sz - sp) return false; /* exception path not implemented */
        p.sp = sp + count;
        p.sc = sc + count;
        p.transfers = p.sc > 14 ? p.sc - 14 : 0;
        if (p.transfers && ep > 0xffffff - 2 * p.transfers) return false;
        for (unsigned i = 0; i < p.transfers; ++i) {
            p.frame[i].word = ep + 2 * i;
            p.frame[i].slot = (sp - sc + 1 + i) & 15;
        }
        p.ep += 2 * p.transfers;
        p.sc -= p.transfers;
    } else {
        if (count > sp || count > sc) return false;
        p.sp = sp - count;
        p.sc = sc - count;
        unsigned want = p.sc < 2 ? 2 - p.sc : 0;
        unsigned available = p.sp - p.sc;
        p.transfers = available < want ? available : want;
        if (ep < 2 * p.transfers) return false;
        for (unsigned i = 0; i < p.transfers; ++i) {
            p.frame[i].word = ep - 2 * (i + 1);
            p.frame[i].slot = (p.sp - p.sc - i) & 15;
        }
        p.ep -= 2 * p.transfers;
        p.sc += p.transfers;
    }
    *out = p; /* failed plans never publish partial state */
    return true;
}
