/* SPDX-License-Identifier: GPL-2.0-or-later
 * Offline diagnostic only. Firmware captures must remain private.
 */
#include "dsp_exec.h"
#include "offline_probe.h"
#include "offline_backing.h"
#include "dma_timeline.h"
#include "frozen_scratch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vp_shadow.h"

static unsigned command_operand_reads;
static bool effects_entry;
static unsigned effects_operand_reads;
static void command_read(void *opaque,uint32_t pc,uint32_t address,uint32_t value,bool instruction)
{
    (void)opaque;
    if(instruction && address<6) {
        ++command_operand_reads;
        if(command_operand_reads<=64)
            printf("COMMAND-READ pc=%06X X=%06X value=%06X instruction=1\n",pc,address,value);
    }
    if(instruction && effects_entry && address>=0x80) {
        if(effects_operand_reads++<32)
            printf("EFFECTS-READ pc=%06X X=%06X value=%06X instruction=1 origin=unresolved-until-correlated\n",pc,address,value);
    }
}

int main(int argc, char **argv)
{
    unsigned char image[8192];
    if ((argc < 3 || argc > 7) || (strcmp(argv[2], "gp") && strcmp(argv[2], "ep"))) return 1;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 1;
    size_t n = fread(image, 1, sizeof(image), f);
    int extra = fgetc(f);
    fclose(f);
    if (n != sizeof(image) || extra != EOF) return 1;
    DspExec *vm = dsp_exec_create(!strcmp(argv[2], "gp"));
    if (!vm) return 1;
    for (unsigned i = 0; i < 2048; ++i) {
        unsigned char *p = image + i * 4;
        uint32_t v = p[0] | ((uint32_t)p[1] << 8) |
                     ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        if (!dsp_exec_write(vm, 2, i, v)) { dsp_exec_destroy(vm); return 1; }
    }
    if (argc >= 4 && argc <= 5 && !strcmp(argv[3], "disassemble")) {
        char *end = NULL;
        unsigned long start = argc == 5 ? strtoul(argv[4], &end, 0) : 0;
        if (start >= 2048 || (argc == 5 && (!argv[4][0] || *end))) {
            dsp_exec_destroy(vm); return 1;
        }
        unsigned limit = (unsigned)start + 128;
        if (limit > 2048) limit = 2048;
        for (unsigned pc = (unsigned)start; pc < limit;) {
            char text[256]; unsigned length = 0;
            if (!dsp_exec_disassemble(vm, pc, text, sizeof(text), &length) || !length) {
                dsp_exec_destroy(vm); return 2;
            }
            printf("%06X: %s\n", pc, text);
            pc += length;
        }
        dsp_exec_destroy(vm); return 0;
    }
    DspOfflineProbe peripheral = {0};
    /* User explicitly reconfirmed reuse of existing profiles for this shadow test. */
    bool shadow=argc==7 && !strcmp(argv[3],"vp-shadow-experiment-v1") && !strcmp(argv[2],"gp");
    VpShadow vp={0};
    if(shadow) {
        FILE *vf=fopen(argv[6],"rb");if(!vf) { dsp_exec_destroy(vm);return 1; }
        bool ok=fread(vp.header,sizeof(vp.header),1,vf)==1 &&
            fread(vp.samples,sizeof(vp.samples),1,vf)==1 && fread(vp.peaks,sizeof(vp.peaks),1,vf)==1;
        int tail=fgetc(vf);fclose(vf);
        if(!ok || tail!=EOF || vp.header[0]!=0x31504656 || vp.header[1]!=1 || vp.header[5]!=32 || vp.header[6]!=32) { dsp_exec_destroy(vm);return 1; }
        for(unsigned i=0;i<1024;++i) if(!vp_shadow_word(vp.samples[i],&vp.converted[i])) { dsp_exec_destroy(vm);return 1; }
        puts("VP SHADOW MODEL: Q1.23 signed saturated nearest-ties-away; bin-major X1400+bin*32; publish at first boot halt before existing one-frame event; NOT hardware validated");
        for(unsigned b=0;b<32;++b) if(vp.header[4]&(1u<<b)) printf("VP-BIN bin=%u peak=%.9g first=%.9g converted=%06X\n",b,vp.peaks[b],vp.samples[b*32],vp.converted[b*32]);
    }
    bool circular = shadow || (argc == 6 && !strcmp(argv[3],"gp-59d2-experiment-v1") && !strcmp(argv[2],"gp"));
    bool timeline = circular || ((argc == 5 || argc == 6) && !strcmp(argv[3], "dma-timeline-experiment-v1") && !strcmp(argv[2], "gp"));
    bool bit9 = timeline || (argc == 5 && !strcmp(argv[3], "bit9-backed-experiment-v1") && !strcmp(argv[2], "gp"));
    DspDmaTimeline clock = {0};
    uint32_t previous_cycles = 0;
    unsigned char scratch[16384], table[32] = {0};
    DspOfflineSpan spans[5] = {0}; DspOfflineBacking backing = {spans, 5};
    DspFrozenScratch frozen;
    if (bit9) {
        FILE *sf = fopen(argv[4], "rb");
        if (!sf) { dsp_exec_destroy(vm); return 1; }
        size_t bytes = fread(scratch, 1, sizeof(scratch), sf);
        int tail = fgetc(sf); fclose(sf);
        if (bytes != sizeof(scratch) || tail != EOF) { dsp_exec_destroy(vm); return 1; }
        spans[0] = (DspOfflineSpan){0x1000, sizeof(table), table, false};
        for (unsigned i = 0; i < 4; ++i) {
            uint32_t physical = 0x2000 + i * 4096;
            for (unsigned j = 0; j < 4; ++j) table[i*8+j] = (uint8_t)(physical >> (j*8));
            spans[i+1] = (DspOfflineSpan){physical, 4096, scratch+i*4096, true};
        }
        peripheral.dma.experimental_bit9 = true;
        peripheral.dma.experimental_gp_59d2 = circular;
        peripheral.dma.resolve = dsp_offline_backing_resolve;
        peripheral.dma.opaque = &backing; peripheral.dma.table = 0x1000; peripheral.dma.max_sge = 3;
        if (argc >= 6) {
            uint8_t rings[0x3000]; FILE *rf=fopen(argv[5],"rb");
            if (!rf) { dsp_exec_destroy(vm); return 1; }
            size_t ring_bytes=fread(rings,1,sizeof(rings),rf);
            int ring_tail=fgetc(rf); fclose(rf);
            if(ring_tail!=EOF || !dsp_frozen_scratch_init(&frozen,scratch,sizeof(scratch),rings,ring_bytes)) {
                dsp_exec_destroy(vm); return 1;
            }
            peripheral.dma.opaque=&frozen.backing; peripheral.dma.max_sge=10;
            puts("FROZEN BACKING: captured low 0000..3FFF and rings 8000..AFFF; gap UNMAPPED; synthetic SG remap; paired non-atomic inputs, NOT live coherence");
            if(circular) puts("EXPERIMENTAL GP 59D2 ONLY: assumes bit-9-clear equals 5BD2; real circular copy/writeback required; NOT hardware validated; EP/CA/59D0 remain unsupported");
        }
        puts("EXPERIMENTAL bit9: GP exact 59E0/59E2 no-extra-effect assumption; 16KiB captured scratch copied into isolated remapped backing; explicit post-instruction DMA service with no elapsed DMA cycles; NOT hardware timing; no CPU ACK injection");
        if (timeline) puts("TIMELINE OVERRIDE: start acceptance, seven descriptor cycles, one cycle/payload word; atomic commit; halt/freeze pause; no read-driven progress; NOT hardware timing");
    }
    bool bound = bit9 || (argc == 4 && (!strcmp(argv[3], "dma-probe") ||
                              !strcmp(argv[3], "counter-experiment-v1") ||
                              !strcmp(argv[3], "counter-halt-experiment-v1") ||
                              !strcmp(argv[3], "single-frame-experiment-v1")));
    if (bound) {
        peripheral.dma.vm = vm;
        peripheral.dma.gp = !strcmp(argv[2], "gp");
        peripheral.experimental_single_frame = bit9 || !strcmp(argv[3], "single-frame-experiment-v1");
        peripheral.experimental_halt = peripheral.experimental_single_frame || !strcmp(argv[3], "counter-halt-experiment-v1");
        peripheral.experimental_counter = peripheral.experimental_halt || !strcmp(argv[3], "counter-experiment-v1");
        peripheral.trace = stdout;
        if (peripheral.experimental_halt)
            puts("EXPERIMENTAL halt-v1: exact C4=1 parks after current instruction; NOT completion or hardware validation");
        printf("mode=%s backing=%s frame_events=%s implicit_dma_service=none\n", argv[3],
            argc >= 6 ? "captured-sparse-low-plus-rings-private-copy" : bit9 ? "captured-16KiB-private-copy" : "none",
            peripheral.experimental_single_frame ? "one-explicit-at-first-halt" : "none");
        if (peripheral.experimental_counter)
            puts("EXPERIMENTAL counter-v1: increment one/completed-modeled-cycle; B2=inclusive-limit/reload-zero; B0=enable; B1=arm/reload-zero; paused-without-execution; no-wrap-IRQ; NOT hardware verified");
        if (!dsp_exec_set_peripherals(vm, dsp_offline_probe_read,
                                     dsp_offline_probe_write, &peripheral)) {
            dsp_exec_destroy(vm); return 1;
        }
        /* Only the bit9 mode attaches captured backing. Unknown registers remain faults. Only the
         * separately selected single-event harness may release the first halt. */
    } else if (argc != 3) { dsp_exec_destroy(vm); return 1; }
    unsigned budget = 100000;
    if(shadow) dsp_exec_set_xram_observer(vm,command_read,NULL);
    uint32_t last_command=0;
    bool dma_failure = false;
    while (budget) {
        if (bound ? dsp_offline_probe_step(&peripheral) : dsp_exec_step(vm)) {
            --budget;
            if(shadow) {
                DspExecSnapshot observation; dsp_exec_snapshot(vm,&observation);
                uint32_t command=0; dsp_exec_read(vm,0,4,&command);
                if(command!=last_command) {
                    printf("COMMAND-STATE next_pc=%06X instructions=%llu X4=%06X previous=%06X\n",
                        observation.pc,(unsigned long long)observation.instructions,command,last_command);
                    last_command=command;
                }
                if(observation.pc==0x68 || observation.pc==0x84 || observation.pc==0x96 || observation.pc==0x99 || observation.pc==0x171)
                    printf("COMMAND-PATH next_pc=%06X instructions=%llu X4=%06X\n",observation.pc,(unsigned long long)observation.instructions,command);
                if(observation.pc==0x171) effects_entry=true;
            }
            if (timeline) {
                DspExecSnapshot at = {0}; dsp_exec_snapshot(vm, &at);
                unsigned before = peripheral.dma.serviced;
                unsigned phase = clock.phase;
                bool ok = dsp_dma_timeline_tick(&clock,&peripheral.dma,at.cycles-previous_cycles);
                previous_cycles = at.cycles;
                if(shadow && peripheral.dma.serviced!=before) {
                    uint32_t shared_command=0;
                    memcpy(&shared_command,frozen.low+0x810,4);
                    printf("DMA-DONE pc=%06X node=%04X control=%06X count=%06X destination=%06X scratch=%06X serviced=%u shadow_backing_command=%06X\n",
                        at.pc,clock.node,clock.words[1],clock.words[2],clock.words[3],clock.words[4],peripheral.dma.serviced,shared_command);
                }
                if (circular && peripheral.dma.serviced != before && clock.node>=0x25 && clock.node<=0x48 && (clock.node-0x25)%7==0) {
                    static const uint32_t sources[]={0x1400,0x1440,0x1420,0x1480,0x14a0,0x1460};
                    unsigned ring=(clock.node-0x25)/7; bool equal=true; unsigned nonzero=0;
                    for(unsigned i=0;i<32;++i) {
                        uint32_t word=0; uint8_t bytes[4];
                        if(shadow) dsp_exec_set_mix_observer(vm,NULL,NULL);
                        bool read=dsp_exec_read(vm,0,sources[ring]+i,&word);
                        if(shadow) dsp_exec_set_mix_observer(vm,vp_shadow_read,&vp);
                        bool encoded=mcpx_dsp_padded24_encode(6,word,bytes);
                        equal=equal && read && encoded && !memcmp(bytes,frozen.rings+ring*0x800+i*4,4);
                        nonzero += word!=0;
                    }
                    uint32_t offset=0;
                    equal=equal && dsp_exec_read(vm,0,0x25+ring*7+4,&offset) && offset==0x80;
                    printf("ring-check index=%u samples=32 nonzero=%u offset=%06X match=%d (offline only)\n",ring,nonzero,offset,equal);
                    if(!equal) { puts("RING COPY VERIFICATION FAILED; no fallback");dma_failure=true;break; }
                }
                if (phase != clock.phase || before != peripheral.dma.serviced || !ok)
                    printf("timeline pc=%06X instructions=%llu cycles=%u phase=%u serviced=%u next=%04X status=%03X ok=%d\n",
                        at.pc,(unsigned long long)at.instructions,at.cycles,clock.phase,
                        peripheral.dma.serviced,peripheral.dma.next,peripheral.dma.status,ok);
                if (!ok) {
                    printf("TIMELINE FAILED node=%04X descriptor=",clock.node);
                    for (unsigned i=0;i<7;++i) printf("%06X ",clock.words[i]);
                    puts("; no fallback/completion"); dma_failure=true; break;
                }
            }
            if (bit9 && !timeline && peripheral.dma.running && !peripheral.dma.frozen) {
                DspExecSnapshot at = {0}; dsp_exec_snapshot(vm, &at);
                printf("EXPERIMENTAL DMA-service boundary pc=%06X instructions=%llu next=%04X\n",
                    at.pc, (unsigned long long)at.instructions, peripheral.dma.next);
                if (!mcpx_dsp_dma_probe_service(&peripheral.dma)) {
                    puts("DMA SERVICE FAILED: unsupported descriptor or unavailable backing; NO completion/fallback");
                    dma_failure = true; break;
                }
                if (peripheral.dma.serviced == 1) {
                    bool equal = true;
                    printf("first-DMA X[0..5]=");
                    for (unsigned i = 0; i < 6; ++i) {
                        uint32_t actual = 0;
                        unsigned offset = 0x800 + i * 4;
                        uint32_t expected = scratch[offset] |
                            ((uint32_t)scratch[offset+1] << 8) |
                            ((uint32_t)scratch[offset+2] << 16);
                        bool readable = dsp_exec_read(vm, 0, i, &actual);
                        equal = equal && readable && actual == expected;
                        printf("%06X ", actual);
                    }
                    printf("captured-header-match=%s (inspection only)\n", equal ? "yes" : "NO");
                    if (!equal) { dma_failure = true; break; }
                }
            }
            continue;
        }
        if(shadow && peripheral.halt_requested && !vp.published) {
            for(unsigned i=0;i<1024;++i) if(!dsp_exec_write(vm,0,0x1400+i,vp.converted[i])) { dma_failure=true;break; }
            if(dma_failure) break;
            vp.published=true;
            dsp_exec_set_mix_observer(vm,vp_shadow_read,&vp);
            printf("VP-PUBLISHED frame=%u sub=%u mask=%08X words=1024 X1400..17FF\n",vp.header[2],vp.header[3],vp.header[4]);
        }
        if (bound && dsp_offline_probe_single_frame(&peripheral)) continue;
        break;
    }
    DspExecSnapshot s;
    dsp_exec_snapshot(vm, &s);
    if(shadow) {
        printf("STOP-REGISTERS");
        for(unsigned i=0;i<64;++i) printf(" %06X",s.registers[i]);
        puts("");
        printf("STOP-COMMAND-X0..5");
        for(unsigned i=0;i<6;++i) {uint32_t word=0;if(!dsp_exec_read(vm,0,i,&word))break;printf(" %06X",word);}
        puts("");
    }
    printf("%s offline: instructions=%llu cycles=%u pc=%06X opcode=%06X fault=%d reason=%s\n",
           argv[2], (unsigned long long)s.instructions, s.cycles, s.pc,
           s.opcode, s.faulted, s.reason);
    if (bound) printf("peripheral-summary accesses=%llu rejected=%llu counter_reads=%llu counter_writes=%llu count=%06X dma_serviced=%u dma_running=%d dma_next=%04X dma_status=%03X SP=%06X SC=%06X OMR=%06X\n",
        (unsigned long long)peripheral.accesses, (unsigned long long)peripheral.rejected,
        (unsigned long long)peripheral.counter_reads, (unsigned long long)peripheral.counter_writes,
        peripheral.counter.count, peripheral.dma.serviced, peripheral.dma.running,
        peripheral.dma.next, peripheral.dma.status,
        s.registers[0x3b], s.registers[0x31], s.registers[0x3a]);
    if (bound && peripheral.dma.running) {
        McpxDspDmaAddress a;
        if (mcpx_dsp_dma_address(peripheral.dma.gp, peripheral.dma.next, 7, &a)) {
            printf("pending-DMA descriptor=%04X words=", peripheral.dma.next);
            for (unsigned i = 0; i < 7; ++i) {
                uint32_t word = 0;
                if (!dsp_exec_read(vm, a.space, a.word + i, &word)) { printf("UNREADABLE "); break; }
                printf("%06X ", word);
            }
            puts("(inspection only; no service)");
        }
    }
    if (!s.faulted && !peripheral.halt_requested && !budget)
        puts("BUDGET EXHAUSTED: NOT completion");
    dsp_exec_destroy(vm);
    if(shadow) {
        uint32_t hash=2166136261u;
        for(unsigned i=0;i<sizeof(frozen.rings);++i) hash=(hash^frozen.rings[i])*16777619u;
        printf("VP-OUTPUT frozen-rings-FNV1a32=%08X (diagnostic comparison, not crypto)\n",hash);
        const char *low_output = getenv("RECOMP_VP_SHADOW_LOW_OUTPUT");
        if(low_output && *low_output) {
            FILE *file=fopen(low_output,"wb");bool saved=false;
            if(file) {saved=fwrite(frozen.low,1,sizeof(frozen.low),file)==sizeof(frozen.low);if(fclose(file))saved=false;}
            printf("COMMAND-OUTPUT low-capture-saved=%d bytes=%zu\n",saved,sizeof(frozen.low));
            if(!saved)dma_failure=true;
        }
        const char *output = getenv("RECOMP_VP_SHADOW_RING_OUTPUT");
        if (output && *output) {
            FILE *file = fopen(output, "wb");
            bool saved = false;
            if (file) {
                saved = fwrite(frozen.rings, 1, sizeof(frozen.rings), file) == sizeof(frozen.rings);
                if (fclose(file) != 0) saved = false;
            }
            printf("VP-OUTPUT ring-capture-saved=%d bytes=%zu\n", saved, sizeof(frozen.rings));
            if (!saved) dma_failure = true;
        }
    }
    if(shadow) printf("VP-SUMMARY published=%d instruction_reads=%u DMA_reads=%u nonzero_reads=%u (inspection reads excluded)\n",vp.published,vp.instruction_reads,vp.dma_reads,vp.nonzero_reads);
    if(shadow) printf("COMMAND-SUMMARY instruction_operand_reads=%u (X0..5 only; not mix arithmetic)\n",command_operand_reads);
    if(shadow) printf("EFFECTS-SUMMARY instruction_XRAM_reads=%u (after P171; origins need correlation)\n",effects_operand_reads);
    if (bound) printf("experimental-frame-events=%u\n", peripheral.frame_events);
    if (peripheral.halt_requested) puts("HALTED: no wake source; NOT command completion");
    return s.faulted ? 2 : dma_failure ? 5 : peripheral.halt_requested ? 4 : 3;
}
