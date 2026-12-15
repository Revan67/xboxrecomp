/*
 * MCPX APU DSP (GP/EP) - Stub implementation
 *
 * The DSP Global Processor (GP) and Encode Processor (EP) handle effects
 * processing (reverb, chorus, etc.) and final output encoding. The full
 * DSP is ~3000 lines of DSP56300 emulation code.
 *
 * For initial audio, we bypass the DSP entirely:
 * - VP mixbins are passed directly to the EP output
 * - GP effects processing is skipped
 * - The EP just copies mixbin 0/1 (front L/R) to the monitor buffer
 *
 * This gives us basic voice playback without effects. The DSP can be
 * connected later for reverb, EQ, and other processing.
 *
 * Copyright (c) 2012 espes
 * Copyright (c) 2019-2025 Matt Borgerson
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 */

#include "apu_state.h"
#include "fpconv.h"
#include "apu_dsp_memory.h"
#include "apu_dsp_sg.h"
#include "apu_dsp_probe.h"

#include <stdlib.h>
#include <string.h>
#include "apu_vp_capture.h"

static uint8_t *dsp_resolve(void *opaque, uint32_t physical, size_t length,
                            bool write)
{
    MCPXAPUState *d = opaque;
    (void)write;
    if (!d->dsp_memory || physical > d->dsp_memory_size ||
        length > d->dsp_memory_size - physical) return NULL;
    return d->dsp_memory + physical;
}

/* Execute a private bootstrap copy only. No callbacks accepting peripheral
 * operations are attached. Never count this as guest DSP execution. */
bool mcpx_apu_dsp_probe_bootstrap(const DSPState *dsp, DspExecSnapshot *result)
{
    if (!dsp || !result || !dsp->bootstrap_loaded) return false;
    DspExec *vm = dsp_exec_create(dsp->is_gp);
    if (!vm) return false;
    for (unsigned i = 0; i < 0x800; ++i) {
        if (!dsp_exec_write(vm, 2, i, dsp->core.pram[i])) {
            dsp_exec_destroy(vm); return false;
        }
    }
    unsigned budget = 10000;
    while (budget && dsp_exec_step(vm)) --budget;
    dsp_exec_snapshot(vm, result);
    dsp_exec_destroy(vm);
    return true; /* diagnostic obtained, NOT DSP program completion */
}

/* Transport only; caller holds lock. The MCPX reference bootstrap loads
 * 0x800 little-endian padded 24-bit words from scratch offset zero. */
bool mcpx_apu_dsp_bootstrap(MCPXAPUState *d, bool gp)
{
    if (!d) return false;
    DSPState *dsp = gp ? d->gp.dsp : d->ep.dsp;
    if (!dsp) return false;
    if (gp) ++d->gp_mapping_epoch;
    dsp->bootstrap_loaded = false;
    uint8_t *image = malloc(0x800 * 4);
    if (!image) return false;
    bool ok = mcpx_dsp_sg_transfer(dsp_resolve, d,
        d->regs[gp ? NV_PAPU_GPSADDR : NV_PAPU_EPSADDR],
        d->regs[gp ? NV_PAPU_GPSMAXSGE : NV_PAPU_EPSMAXSGE],
        0, image, 0x800 * 4, false);
    if (ok) {
        for (unsigned i = 0; i < 0x800; ++i)
            dsp->core.pram[i] = (uint32_t)image[i * 4] |
                ((uint32_t)image[i * 4 + 1] << 8) |
                ((uint32_t)image[i * 4 + 2] << 16);
        for (unsigned i = 0; i < DSP_PRAM_SIZE; ++i)
            dsp->core.pram_opcache[i] = NULL;
        dsp->bootstrap_loaded = true;
        if (gp && d->gp_bootstrap_loads < 2)
            ++d->gp_bootstrap_loads;
    }
    free(image);
    const char *probe = getenv("RECOMP_APU_DSP_BOOT_PROBE");
    if (ok && probe && !strcmp(probe, "1")) {
        DspExecSnapshot result = {0};
        if (mcpx_apu_dsp_probe_bootstrap(dsp, &result))
            fprintf(stderr, "[APU-DSP-PROBE] %s private-copy instructions=%llu"
                    " pc=%06X fault=%d reason=%s; NO guest completion or output\n",
                    gp ? "GP" : "EP", (unsigned long long)result.instructions,
                    result.pc, result.faulted, result.faulted ? result.reason : "budget exhausted");
        else fprintf(stderr, "[APU-DSP-PROBE] allocation/image failure; no execution\n");
    }
    return ok;
}

/* Caller holds the APU lock. Unknown registers, including reset/bootstrap,
 * are diagnosed rather than presented as an implemented DSP operation.
 * The legacy output path remains until the execution backend is verified. */
bool mcpx_apu_dsp_mmio(MCPXAPUState *d, bool gp, uint32_t offset,
                        unsigned size, bool write, uint32_t *value)
{
    DSPState *dsp = gp ? d->gp.dsp : d->ep.dsp;
    uint32_t *word = mcpx_dsp_host_word(dsp, offset, size, NULL);
    if (dsp && write && offset == NV_PAPU_GPRST && size == 4) {
        uint32_t *reset = gp ? &d->gp.regs[offset] : &d->ep.regs[offset];
        uint32_t old = *reset;
        *reset = *value; /* requested control, not an execution result */
        if ((*value & 3) != 3) {
            if (gp) ++d->gp_mapping_epoch;
            dsp->bootstrap_loaded = false;
        } else if ((old & 3) != 3) {
            bool loaded = mcpx_apu_dsp_bootstrap(d, gp);
            fprintf(stderr, "[APU-DSP] %s bootstrap %s; instruction execution"
                            " and reset semantics remain UNIMPLEMENTED\n",
                    gp ? "GP" : "EP", loaded ? "loaded" : "FAILED");
        }
        /* Loading PRAM is not successful reset or command execution. */
    }
    if (word && (!write || mcpx_dsp_host_write(dsp, offset, size, *value))) {
        if (!write) *value = *word;
        return true;
    }
    /* Count every failure; bound logging so diagnostics cannot flood startup. */
    if (d->dsp_unsupported_mmio++ < 8)
        fprintf(stderr, "[APU-DSP] UNIMPLEMENTED/INVALID %s %s offset=%04X size=%u"
                        " value=%08X; no DSP operation completed\n",
                gp ? "GP" : "EP", write ? "write" : "read", offset, size, *value);
    return false;
}

/* ── DSP command doorbell acknowledgement ────────────────────────────────
 *
 * DirectSound does not stop at creating the device. It hands the audio DSP a
 * command block in guest RAM, writes a command word, and spins until the DSP
 * writes zero back. On real hardware the GP runs a DSP56300 program that does
 * that. Here the DSP is a passthrough stub, so the word never changes and the
 * title hangs inside DirectSound initialisation -- which on Wreckless gates the
 * entire engine, not just audio.
 *
 * RECOMP_APU_DSP_ACK=<addr>[,<addr>...] clears those guest dwords once per APU
 * frame, which is what "the command completed" looks like to the title.
 *
 * ponytail: this is a handshake acknowledgement, not a DSP. It says every
 * command succeeded instantly and computes nothing, so anything whose *result*
 * the title reads back will still be wrong. The real fix is DSP56300 emulation
 * in the GP/EP; this exists so audio init stops blocking everything behind it.
 *
 * The address is not derivable from the APU registers: GPSADDR/GPFADDR/
 * EPSADDR/EPFADDR point at the DSP's own scratch and frame memory, while the
 * command block is a DirectSound heap allocation. On Wreckless the registers
 * read 0x01504000 / 0x014EC000 / 0x0151C000 / 0x014F0000 and the doorbell is at
 * 0x014F8810 -- inside none of them. So it has to be observed: run with
 * RECOMP_WATCHDOG_SECS and the spin shows up as ebx plus the poll offset.
 */
#define APU_DSP_ACK_MAX 8
static uint32_t s_dsp_ack[APU_DSP_ACK_MAX];
static int s_dsp_ack_count = -1;

static void dsp_ack_init(void)
{
    const char *spec = getenv("RECOMP_APU_DSP_ACK");
    char buf[256], *p, *end;

    s_dsp_ack_count = 0;
    if (!spec || !*spec)
        return;
    strncpy(buf, spec, sizeof buf - 1);
    buf[sizeof buf - 1] = 0;
    for (p = buf; *p && s_dsp_ack_count < APU_DSP_ACK_MAX; ) {
        unsigned long v = strtoul(p, &end, 0);
        if (end == p)
            break;
        if (v)
            s_dsp_ack[s_dsp_ack_count++] = (uint32_t)v;
        p = (*end == ',') ? end + 1 : end;
    }
    if (s_dsp_ack_count)
        fprintf(stderr, "[APU] DSP doorbell ack: %d address(es), first 0x%08X\n",
                s_dsp_ack_count, s_dsp_ack[0]);
}

/* SUM EVERY MIXBIN THE GUEST ROUTED TO, NOT JUST THE FIRST TWO.
 *
 * Default ON. RECOMP_APU_MIXDOWN_ALL=0 restores the previous two-bin read,
 * because this changes audible output for every title and an escape hatch
 * costs one branch. */
static int mcpx_apu_mixdown_all(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_APU_MIXDOWN_ALL");
        on = (e && *e) ? (atoi(e) != 0) : 1;
    }
    return on;
}

static void dsp_ack_frame(MCPXAPUState *d)
{
    int i;

    if (s_dsp_ack_count < 0)
        dsp_ack_init();
    if (!d->ram_ptr)
        return;
    for (i = 0; i < s_dsp_ack_count; i++) {
        uint32_t *slot = (uint32_t *)(d->ram_ptr + s_dsp_ack[i]);
        if (*slot) {
            static int shown[APU_DSP_ACK_MAX];
            if (shown[i]++ < 3)
                fprintf(stderr, "[APU] DSP doorbell 0x%08X: command 0x%08X"
                                " acknowledged\n", s_dsp_ack[i], *slot);
            *slot = 0;
        }
    }
}

void mcpx_apu_dsp_init(MCPXAPUState *d)
{
    /* Allocate minimal DSP state for GP and EP.
     * We need these to exist so reset doesn't crash,
     * but they won't actually run DSP programs. */
    d->gp.dsp = (DSPState *)calloc(1, sizeof(DSPState));
    d->ep.dsp = (DSPState *)calloc(1, sizeof(DSPState));

    if (d->gp.dsp) d->gp.dsp->is_gp = true;
    if (d->ep.dsp) d->ep.dsp->is_gp = false;

    d->gp.realtime = false;
    d->ep.realtime = false;

    fprintf(stderr, "[APU] DSP GP/EP initialized (STUBBED - passthrough mode)\n");
}

void mcpx_apu_update_dsp_preference(MCPXAPUState *d)
{
    /* In the real xemu, this reads settings to decide whether
     * GP/EP should run in realtime or cached mode. We ignore it. */
    (void)d;
}

void mcpx_apu_dsp_frame(MCPXAPUState *d,
                         float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME])
{
    vp_capture_once(d,mixbins); /* opt-in snapshot before compatibility ACK/mixdown */
    /* Bypass DSP: take mixbin 0 (front-left) and mixbin 1 (front-right)
     * and write them directly to the monitor frame buffer as the final
     * EP output.
     *
     * The Xbox DirectSound typically routes:
     *   Mixbin 0 = Front Left
     *   Mixbin 1 = Front Right
     *   Mixbin 2 = Center (often unused in stereo)
     *   Mixbin 3 = LFE
     *   Mixbin 4-5 = Rear L/R
     *
     * For stereo output, bins 0 and 1 are what we want.
     */

    int off = (d->ep_frame_div % 8) * NUM_SAMPLES_PER_FRAME;

    dsp_ack_frame(d);

    if (d->monitor.point != MCPX_APU_DEBUG_MON_VP) {
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            /* Bins 2..31 used to be computed and then dropped on the floor.
             * On hardware the GP and EP mix the submixes down; here they are
             * stubs, so thirty of thirty-two bins were discarded every frame
             * with no counter anywhere to say so.
             *
             * Measured on Jet Set Radio Future, one 200 s gameplay run, with
             * a positive control moving beside it:
             *
             *     [APU-BIN] 2D heard=557466 lost=0
             *               3D heard=0      lost=377768
             *               lost by bin: 6,7,8,9,10
             *
             * 557,466 music voice-frames heard and none lost; 377,768 effect
             * voice-frames produced correctly and thrown away. The title's 3D
             * positional voices -- its sound effects -- are routed to bins 6
             * to 10 by the guest's own V0BIN..V3BIN, and music on 2D voices
             * lands in bins 0 and 1, which is why the music was always
             * audible and no effect ever was. Every instrument upstream of
             * this line read healthy.
             *
             * Gating the HRTF submix override was tried first and did not fix
             * it, so the defect is the width of this mixdown and nothing else.
             *
             * Even bins left, odd bins right, which preserves the stereo
             * pairing the guest set up -- bins 6/7 and 8/9 arrive with matched
             * counts. This is not what a real EP does; it is the cheapest
             * mixdown that stops discarding audio. */
            float left, right;
            if (mcpx_apu_mixdown_all()) {
                left = 0.0f;
                right = 0.0f;
                for (int b = 0; b < NUM_MIXBINS; ++b) {
                    if (b & 1) right += mixbins[b][i];
                    else       left  += mixbins[b][i];
                }
            } else {
                left = mixbins[0][i];
                right = mixbins[1][i];
            }
            /* Clamp to [-1, 1] range */
            if (left > 1.0f) left = 1.0f;
            if (left < -1.0f) left = -1.0f;
            if (right > 1.0f) right = 1.0f;
            if (right < -1.0f) right = -1.0f;

            /* Convert to 16-bit and write (not accumulate) into frame buffer.
             * Each of the 8 sub-frames writes its own 32-sample slice. */
            d->monitor.frame_buf[off + i][0] = (int16_t)(left * 32767.0f);
            d->monitor.frame_buf[off + i][1] = (int16_t)(right * 32767.0f);
        }
    }

    g_dbg.gp.cycles = 0;
    g_dbg.ep.cycles = 0;
}
