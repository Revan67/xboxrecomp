/* Standalone diagnostic adapter; bundled interpreter remains GPL-2.0-or-later. */
#pragma once
#include <stdint.h>
void dsp_port_xram_read(uint32_t address,uint32_t value);
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <assert.h>
void dsp_port_fault(const char *reason, const char *file, unsigned line);
void dsp_port_check_program(uint32_t address);
void dsp_port_program_written(uint32_t address);
void dsp_port_mix_read(uint32_t address,uint32_t value);
/* Never compile safety/unsupported-operation checks out in Release. */
#undef assert
#define assert(x) do { if (!(x)) dsp_port_fault(#x, __FILE__, __LINE__); } while (0)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define DPRINTF(...) ((void)0)
#define trace_dsp56k_execute_instruction(...) ((void)0)
#define trace_dsp56k_execute_instruction_disasm(...) ((void)0)
#define trace_event_get_state(...) 0
static inline uint32_t ldl_le_p(const void *p) {
    const uint8_t *b = p;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}
static inline void stl_le_p(void *p, uint32_t value) {
    uint8_t *b = p;
    for (unsigned i = 0; i < 4; ++i) b[i] = (uint8_t)(value >> (8 * i));
}
