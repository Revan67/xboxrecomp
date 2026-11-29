/* GPL-2.0-or-later adapter to the bundled DSP interpreter; see interp/COPYING.
 * Faults stop this diagnostic processor, never the working playback path.
 */
#include "dsp_exec.h"
#include "interp/dsp_cpu.h"
#include "interp/dsp_port.h"
#include <setjmp.h>

struct DspExec {
    dsp_core_t core;
    jmp_buf failure;
    bool armed, faulted;
    bool program_valid[DSP_PRAM_SIZE];
    uint64_t instructions;
    uint32_t fault_pc, fault_opcode;
    char reason[192];
    DspExecPeripheralRead read;
    DspExecPeripheralWrite write;
    void *peripheral_opaque;
    DspExecMixRead mix_observer;
    void *mix_opaque;
    bool executing;
    DspExecMixRead xram_observer;
    void *xram_opaque;
};
bool dsp_exec_matches_processor(const DspExec *vm, bool gp)
{
    return vm && !!vm->core.is_gp == gp;
}
#ifdef _MSC_VER
static __declspec(thread) DspExec *active;
#else
static _Thread_local DspExec *active;
#endif
bool dsp_exec_set_mix_observer(DspExec *vm,DspExecMixRead callback,void *opaque)
{
    if(!vm || active) return false;
    vm->mix_observer=callback;vm->mix_opaque=opaque;return true;
}
void dsp_port_mix_read(uint32_t address,uint32_t value)
{
    if(active && active->mix_observer)
        active->mix_observer(active->mix_opaque,active->core.pc,address,value,active->executing);
}
bool dsp_exec_set_xram_observer(DspExec *vm,DspExecMixRead callback,void *opaque)
{
    if(!vm || active) return false;
    vm->xram_observer=callback;vm->xram_opaque=opaque;return true;
}
void dsp_port_xram_read(uint32_t address,uint32_t value)
{
    if(active && active->xram_observer)
        active->xram_observer(active->xram_opaque,active->core.pc,address,value,active->executing);
}

void dsp_port_fault(const char *reason, const char *file, unsigned line)
{
    if (!active || !active->armed) {
        fprintf(stderr, "DSP harness unguarded fault: %s (%s:%u)\n", reason, file, line);
        abort();
    }
    active->faulted = true;
    active->fault_pc = active->core.pc;
    active->fault_opcode = active->core.cur_inst;
    snprintf(active->reason, sizeof(active->reason), "%s (line %u)", reason, line);
    longjmp(active->failure, 1);
}
void dsp_port_check_program(uint32_t address)
{
    if (!active || address >= DSP_PRAM_SIZE || !active->program_valid[address])
        dsp_port_fault("unloaded/out-of-range instruction word", __FILE__, __LINE__);
}
void dsp_port_program_written(uint32_t address)
{
    if (!active || address >= DSP_PRAM_SIZE)
        dsp_port_fault("out-of-range program write", __FILE__, __LINE__);
    active->program_valid[address] = true;
}
static uint32_t peripheral_read(dsp_core_t *core, uint32_t address)
{
    (void)core;
    uint32_t value = 0;
    if (active && active->read &&
        active->read(active->peripheral_opaque, address, &value)) {
        if (value > 0xffffff)
            dsp_port_fault("peripheral returned non-24-bit data", __FILE__, __LINE__);
        return value;
    }
    char reason[128];
    snprintf(reason, sizeof(reason), "DSP peripheral read %06X not implemented", address);
    dsp_port_fault(reason, __FILE__, __LINE__);
    return 0;
}
static void peripheral_write(dsp_core_t *core, uint32_t address, uint32_t value)
{
    (void)core;
    if (active && active->write &&
        active->write(active->peripheral_opaque, address, value)) return;
    char reason[128];
    snprintf(reason, sizeof(reason), "DSP peripheral write %06X = %06X not implemented", address, value);
    dsp_port_fault(reason, __FILE__, __LINE__);
}
/* No nested calls or concurrent use: the APU integration must own its lock. */
#define ENTER(vm) do { if (!(vm) || (vm)->faulted || active) return false; \
    active = (vm); (vm)->armed = true; \
    if (setjmp((vm)->failure)) { (vm)->armed = false; active = NULL; return false; } } while (0)
#define LEAVE(vm) do { (vm)->executing = false; (vm)->armed = false; active = NULL; } while (0)

DspExec *dsp_exec_create(bool gp)
{
    DspExec *vm = calloc(1, sizeof(*vm));
    if (!vm) return NULL;
    vm->core.is_gp = gp;
    vm->core.read_peripheral = peripheral_read;
    vm->core.write_peripheral = peripheral_write;
    if (!dsp_exec_reset(vm)) { free(vm); return NULL; }
    return vm;
}
void dsp_exec_destroy(DspExec *vm) { free(vm); }
bool dsp_exec_disassemble(DspExec *vm, uint32_t address, char *text,
                         unsigned capacity, unsigned *length)
{
    if (!vm || vm->faulted || active || !text || !capacity || !length) return false;
    uint32_t saved_pc = vm->core.pc;
    active = vm; vm->armed = true;
    if (setjmp(vm->failure)) {
        vm->core.pc = saved_pc;
        vm->armed = false; active = NULL;
        return false;
    }
    vm->core.pc = address;
    *length = dsp56k_disassemble_current(&vm->core, text, capacity);
    vm->core.pc = saved_pc;
    LEAVE(vm);
    return true;
}
bool dsp_exec_set_peripherals(DspExec *vm, DspExecPeripheralRead read,
                             DspExecPeripheralWrite write, void *opaque)
{
    if (!vm || active) return false;
    vm->read = read;
    vm->write = write;
    vm->peripheral_opaque = opaque;
    return true;
}
bool dsp_exec_reset(DspExec *vm)
{
    if (!vm || active) return false;
    vm->faulted = false;
    ENTER(vm);
    dsp56k_reset_cpu(&vm->core);
    vm->core.cycle_count = vm->core.cur_inst = 0;
    vm->core.is_idle = false;
    vm->instructions = 0;
    vm->fault_pc = vm->fault_opcode = 0;
    vm->reason[0] = 0;
    LEAVE(vm);
    return true;
}
bool dsp_exec_write(DspExec *vm, unsigned space, uint32_t word, uint32_t value)
{
    ENTER(vm);
    dsp56k_write_memory(&vm->core, (int)space, word, value);
    LEAVE(vm);
    return true;
}
bool dsp_exec_read(DspExec *vm, unsigned space, uint32_t word, uint32_t *value)
{
    if (!value) return false;
    ENTER(vm);
    *value = dsp56k_read_memory(&vm->core, (int)space, word);
    LEAVE(vm);
    return true;
}
bool dsp_exec_step(DspExec *vm)
{
    ENTER(vm);
    vm->executing=true;
    dsp56k_execute_instruction(&vm->core);
    vm->core.cycle_count += vm->core.instr_cycle;
    ++vm->instructions;
    LEAVE(vm);
    return true;
}
void dsp_exec_snapshot(const DspExec *vm, DspExecSnapshot *out)
{
    if (!vm || !out) return;
    out->pc = vm->core.pc; out->cycles = vm->core.cycle_count;
    out->opcode = vm->faulted ? vm->fault_opcode : vm->core.cur_inst;
    out->fault_pc = vm->fault_pc; out->faulted = vm->faulted;
    out->instructions = vm->instructions;
    memcpy(out->registers, vm->core.registers, sizeof(out->registers));
    memcpy(out->reason, vm->reason, sizeof(out->reason));
}
