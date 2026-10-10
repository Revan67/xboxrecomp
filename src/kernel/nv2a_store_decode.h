#ifndef NV2A_STORE_DECODE_H
#define NV2A_STORE_DECODE_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* Deliberately narrow MOV-store decoder. Unknown/RMW/vector instructions are
 * rejected, never skipped. The fault supplied the effective address already.
 * Registers use x86 encoding order (AX,CX,DX,BX,SP,BP,SI,DI,R8..R15). */
static int nv2a_decode_store(const uint8_t *code, size_t available,
                             const uint64_t regs[16], uint64_t *value,
                             unsigned *width, unsigned *length)
{
    unsigned at = 0, word = 0, rex = 0, op, modrm, mod, rm, reg, bytes;
#define NEED(n) do { if (at + (n) > available || at + (n) > 15) return 0; } while (0)
    NEED(1);
    if (code[at] == 0x66) { word = 1; at++; NEED(1); }
    if ((code[at] & 0xF0) == 0x40) { rex = code[at++]; NEED(1); }
    op = code[at++];
    if (op != 0x88 && op != 0x89 && op != 0xC6 && op != 0xC7) return 0;
    NEED(1); modrm = code[at++]; mod = modrm >> 6; rm = modrm & 7;
    reg = ((modrm >> 3) & 7) | ((rex & 4) ? 8 : 0);
    if (mod == 3) return 0;
    if ((op == 0xC6 || op == 0xC7) && ((modrm >> 3) & 7)) return 0;
    if (rm == 4) {
        NEED(1);
        rm = code[at++] & 7;
        if (!mod && rm == 5) { NEED(4); at += 4; }
    } else if (!mod && rm == 5) { NEED(4); at += 4; }
    if (mod == 1) { NEED(1); at++; }
    if (mod == 2) { NEED(4); at += 4; }
    bytes = (op == 0x88 || op == 0xC6) ? 1 : (rex & 8) ? 8 : word ? 2 : 4;
    if (op == 0xC6 || op == 0xC7) {
        unsigned immediate = bytes == 8 ? 4 : bytes;
        uint32_t v = 0;
        NEED(immediate); memcpy(&v, code + at, immediate); at += immediate;
        *value = bytes == 8 ? (uint64_t)(int64_t)(int32_t)v : v;
    } else {
        *value = bytes == 1 && !rex && reg >= 4 ? regs[reg-4] >> 8 : regs[reg];
    }
    *width = bytes; *length = at;
#undef NEED
    return 1;
}
#endif
