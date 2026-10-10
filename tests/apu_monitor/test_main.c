/* Exercise real DSP passthrough and monitor with a deterministic silent sink. */
#include "apu_state.h"
#include "apu.h"
#include "apu_xaudio2.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern volatile int g_audio_muted;
static int preferred = 1024, active = 1, accept = 1, submissions, samples;
static int count_delivery_checks = 1;
static int16_t captured[2048][2];
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
int xa2_init(void) { return 1; }
void xa2_shutdown(void) {}
int xa2_is_active(void) { return active; }
int xa2_get_buffer_size(void) { return preferred; }
int xa2_submit_samples(const int16_t *pcm, int count) {
    if (count_delivery_checks) { CHECK(count > 0 && count <= 2048); }
    else if (count <= 0 || count > 2048) abort();
    memcpy(captured, pcm, count * 2 * sizeof(int16_t));
    ++submissions; samples = count; return accept;
}
static void reset(MCPXAPUState *d) {
    memset(d, 0, sizeof(*d)); memset(captured, 0, sizeof(captured));
    submissions = samples = 0; preferred = 1024; active = accept = 1; g_audio_muted = 0;
}
static void subframe(MCPXAPUState *d, int guest, float value) {
    float bins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME] = {0};
    if (guest) {
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; ++i) {
            bins[0][i] = value; bins[1][i] = -value;
        }
        mcpx_apu_dsp_frame(d, bins);
    }
    d->monitor.guest_frame_ready = guest != 0;
    mcpx_apu_monitor_frame(d); ++d->ep_frame_div;
}
static void block(MCPXAPUState *d, int guest, float value) {
    for (int i = 0; i < 32; ++i) subframe(d, guest, value);
}
int main(void) {
    MCPXAPUState *d = calloc(1, sizeof(*d)); CHECK(d != NULL);
    reset(d);
    for (int i = 0; i < 32; ++i) {
        subframe(d, 1, (i + 1) / 64.0f);
        CHECK(submissions == (i == 31));
    }
    CHECK(samples == 1024);
    for (int i = 0; i < 1024; ++i) {
        int16_t expected = (int16_t)(((i / 32 + 1) / 64.0f) * 32767.0f);
        CHECK(captured[i][0] == expected); CHECK(captured[i][1] == -expected);
    }
    for (int i = 0; i < 256; ++i) CHECK(d->monitor.frame_buf[i][0] == 0);
    reset(d); memset(d->monitor.frame_buf, 0x5a, sizeof(d->monitor.frame_buf));
    block(d, 0, 0); CHECK(submissions == 1);
    for (int i = 0; i < 1024; ++i) CHECK(captured[i][0] == 0 && captured[i][1] == 0);
    reset(d); g_audio_muted = 1; block(d, 1, .5f);
    for (int i = 0; i < 1024; ++i) CHECK(captured[i][0] == 0 && captured[i][1] == 0);
    reset(d);
    int16_t ramp[2048]; for (int i = 0; i < 2048; ++i) ramp[i] = (int16_t)i;
    int slot = apu_mixer_alloc_voice(); CHECK(slot >= 0);
    APUMixerVoice *voice = apu_mixer_get_voice(slot);
    voice->pcm_data = ramp; voice->pcm_bytes = sizeof(ramp);
    voice->num_channels = 1; voice->sample_rate = 48000; voice->volume = 1.0f;
    apu_mixer_play(slot, 0);
    for (int i = 0; i < 8; ++i) subframe(d, 0, 0);
    CHECK(voice->play_offset == ((uint64_t)256 << 16)); CHECK(submissions == 0);
    for (int i = 0; i < 24; ++i) subframe(d, 0, 0);
    CHECK(voice->play_offset == ((uint64_t)1024 << 16)); CHECK(submissions == 1);
    for (int i = 0; i < 1024; ++i) CHECK(captured[i][0] == ramp[i] && captured[i][1] == ramp[i]);
    apu_mixer_free_voice(slot);
    reset(d); accept = 0; block(d, 1, .25f); CHECK(d->monitor.pending_samples == 0);
    accept = 1; block(d, 1, .5f); CHECK(submissions == 2);
    CHECK(captured[0][0] == (int16_t)(.5f * 32767.0f));
    reset(d); preferred = 4096; block(d, 1, .5f); CHECK(submissions == 0);
    preferred = 300; block(d, 1, .5f); CHECK(submissions == 0);
    reset(d); preferred = 256; for (int i = 0; i < 8; ++i) subframe(d, 1, .5f);
    CHECK(submissions == 1 && samples == 256);
    reset(d); preferred = 2048; block(d, 1, .25f); CHECK(submissions == 0);
    block(d, 1, .5f); CHECK(submissions == 1 && samples == 2048);
    CHECK(captured[0][0] == (int16_t)(.25f * 32767.0f));
    CHECK(captured[1024][0] == (int16_t)(.5f * 32767.0f));
    reset(d); active = 0; block(d, 1, .5f); CHECK(submissions == 0 && d->monitor.pending_samples == 0);
    reset(d); qemu_mutex_init(&d->lock); qemu_cond_init(&d->cond);
    CHECK(mcpx_apu_irq_pending(NULL) == 0);
    d->regs[NV_PAPU_ISTS] = NV_PAPU_ISTS_FEVINTSTS;
    CHECK(mcpx_apu_irq_pending(d) == 0); /* source masked */
    CHECK(d->regs[NV_PAPU_ISTS] == NV_PAPU_ISTS_FEVINTSTS);
    d->regs[NV_PAPU_IEN] = NV_PAPU_ISTS_FEVINTSTS;
    CHECK(mcpx_apu_irq_pending(d) == 0); /* global enable absent */
    d->regs[NV_PAPU_IEN] |= NV_PAPU_ISTS_GINTSTS;
    CHECK(mcpx_apu_irq_pending(d) == 1);
    CHECK(mcpx_apu_irq_pending(d) == 1); /* level, not consumed by polling */
    mcpx_apu_mmio_write(d, NV_PAPU_ISTS, NV_PAPU_ISTS_FEVINTSTS, 4);
    CHECK(mcpx_apu_irq_pending(d) == 0);
    d->regs[NV_PAPU_IEN] = NV_PAPU_ISTS_GINTSTS | NV_PAPU_ISTS_FETINTSTS;
    d->regs[NV_PAPU_FECTL] = NV_PAPU_FECTL_FEMETHMODE_TRAPPED;
    d->set_irq = true;
    CHECK(mcpx_apu_irq_pending(d) == 1); CHECK(!d->set_irq);
    CHECK(d->regs[NV_PAPU_FECTL] == NV_PAPU_FECTL_FEMETHMODE_TRAPPED);
    mcpx_apu_mmio_write(d, NV_PAPU_ISTS, ~0u, 4);
    CHECK(mcpx_apu_irq_pending(d) == 1); /* trap remains until guest services it */
    mcpx_apu_mmio_write(d, NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING, 4);
    mcpx_apu_mmio_write(d, NV_PAPU_ISTS, ~0u, 4);
    CHECK(mcpx_apu_irq_pending(d) == 0);
    uint32_t low[1024], contiguous[1024];
    memset(low, 0x5a, sizeof(low)); memset(contiguous, 0, sizeof(contiguous));
    g_apu_ram_ptr = (uint8_t *)low;
    mcpx_apu_set_voice_memory(d, (uint8_t *)contiguous, sizeof(contiguous));
    d->regs[NV_PAPU_VPVADDR] = 128;
    mcpx_apu_mmio_write(d, 0x20000 + NV1BA0_PIO_SET_CURRENT_VOICE, 1, 4);
    mcpx_apu_mmio_write(d, 0x20000 + NV1BA0_PIO_SET_VOICE_CFG_FMT, 0x12345678, 4);
    CHECK(contiguous[(256 + NV_PAVS_VOICE_CFG_FMT) / 4] == 0x12345678);
    CHECK(low[(256 + NV_PAVS_VOICE_CFG_FMT) / 4] == 0x5a5a5a5a);
    /* Invalid explicit-bank addresses must not wrap or fall back to low RAM. */
    d->regs[NV_PAPU_VPVADDR] = UINT32_MAX - 127;
    mcpx_apu_mmio_write(d, 0x20000 + NV1BA0_PIO_SET_VOICE_CFG_FMT, 0xdeadbeef, 4);
    CHECK(contiguous[(256 + NV_PAVS_VOICE_CFG_FMT) / 4] == 0x12345678);
    CHECK(low[NV_PAVS_VOICE_CFG_FMT / 4] == 0x5a5a5a5a);
    d->regs[NV_PAPU_VPVADDR] = 128;
    mcpx_apu_set_voice_memory(d, NULL, 0);
    mcpx_apu_mmio_write(d, 0x20000 + NV1BA0_PIO_SET_VOICE_CFG_FMT, 0x76543210, 4);
    CHECK(low[(256 + NV_PAVS_VOICE_CFG_FMT) / 4] == 0x76543210);
    g_apu_ram_ptr = NULL;
    qemu_mutex_destroy(&d->lock);
    free(d);
    /* Exercise real pacing-thread startup, bounded delivery and shutdown
     * against the fake sink. Do not assert scheduler-specific throughput. */
    submissions = samples = 0; preferred = 1024; active = accept = 1;
    count_delivery_checks = 0; /* lifecycle delivery count is scheduler-dependent */
    MCPXAPUState *threaded = mcpx_apu_init_standalone(NULL);
    CHECK(threaded != NULL);
    qemu_mutex_lock(&threaded->lock);
    threaded->regs[NV_PAPU_TVL2D] = 0xffff;
    threaded->regs[NV_PAPU_TVL3D] = 0xffff;
    threaded->regs[NV_PAPU_TVLMP] = 0xffff;
    mcpx_apu_mmio_write(threaded, NV_PAPU_SECTL, 8, 4);
    qemu_mutex_unlock(&threaded->lock);
    Sleep(100);
    mcpx_apu_shutdown(threaded);
    count_delivery_checks = 1;
    CHECK(submissions > 0 && samples == 1024);
    CHECK(g_state == NULL);
    printf("APU monitor/IRQ: %u checks passed\n", checks); return 0;
}
