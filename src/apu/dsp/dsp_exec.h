/* Isolated, fail-closed interpreter harness. Not connected to live APU output
 * or guest DMA. Calls must be serialized (upstream decoder caches are shared).
 * Linking the interpreter brings GPL-2.0-or-later requirements; see interp/COPYING.
 * SEN currently supports coherent resident stacks only (SP=SC<=14). Required
 * external spill/fill, stack exceptions, and unsupported SSH shapes fault;
 * enabling SEN does not claim a complete stack-extension controller.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
typedef struct DspExec DspExec;
/* Optional passive mixbuffer observation; must not reenter or mutate VM.
 * instruction=false distinguishes harness/DMA reads from instruction operands. */
typedef void (*DspExecMixRead)(void *,uint32_t,uint32_t,uint32_t,bool);
bool dsp_exec_set_mix_observer(DspExec *,DspExecMixRead,void *);
/* Passive ordinary X-RAM reads, separately classified from mixbuffer reads. */
bool dsp_exec_set_xram_observer(DspExec *,DspExecMixRead,void *);
/* Return false for unknown/unsupported operations. Read outputs are committed
 * only on success. Callbacks must not reenter the interpreter. */
typedef bool (*DspExecPeripheralRead)(void *opaque, uint32_t address, uint32_t *value);
typedef bool (*DspExecPeripheralWrite)(void *opaque, uint32_t address, uint32_t value);
bool dsp_exec_set_peripherals(DspExec *vm, DspExecPeripheralRead read,
                             DspExecPeripheralWrite write, void *opaque);
typedef struct DspExecSnapshot {
    uint32_t pc, cycles, opcode, fault_pc;
    uint64_t instructions;
    uint32_t registers[64];
    bool faulted;
    char reason[192];
} DspExecSnapshot;
DspExec *dsp_exec_create(bool gp);
/* Read-only binding validation; null never matches either processor. */
bool dsp_exec_matches_processor(const DspExec *vm, bool gp);
void dsp_exec_destroy(DspExec *vm);
bool dsp_exec_reset(DspExec *vm);
bool dsp_exec_write(DspExec *vm, unsigned space, uint32_t word, uint32_t value);
bool dsp_exec_read(DspExec *vm, unsigned space, uint32_t word, uint32_t *value);
bool dsp_exec_step(DspExec *vm);
void dsp_exec_snapshot(const DspExec *vm, DspExecSnapshot *out);
/* Diagnostic decode only; does not execute or change architectural PC. */
bool dsp_exec_disassemble(DspExec *vm, uint32_t address, char *text,
                         unsigned capacity, unsigned *length);
