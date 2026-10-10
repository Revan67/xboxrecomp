#ifndef NV2A_VERTEX_PROGRAM_H
#define NV2A_VERTEX_PROGRAM_H
#include <stdint.h>
#include <string.h>
#include <math.h>

/* Bounded NV2A vertex-program subset used by the captured UI path. Token
 * fields, R12/oPos alias and paired MAC/ILU ordering follow xemu's vsh-prog.c.
 * Unsupported context-writing/special-function programs
 * return failure; callers must not draw their raw inputs as screen positions. */
typedef struct Nv2aVertexProgram {
    uint32_t code[136][4], valid[136], load, start, constant_load;
    float constants[192][4];
} Nv2aVertexProgram;
typedef struct Nv2aVertexOutput {
    float reg[16][4];
    uint32_t mask[16];
} Nv2aVertexOutput;

static inline int nv2a_vp_upload(Nv2aVertexProgram *p, uint32_t method, uint32_t value)
{
    if (method == 0x1E9C) { p->load = value; return 1; }
    if (method == 0x1EA0) { p->start = value; return 1; }
    if (method == 0x1EA4) { p->constant_load = value; return 1; }
    if (method >= 0x0B00 && method < 0x0B80) {
        unsigned component = ((method - 0x0B00) / 4) % 4;
        if (p->load < 136) {
            if (!component) p->valid[p->load] = 0;
            p->code[p->load][component] = value;
            p->valid[p->load] |= 1u << component;
        }
        if (component == 3 && p->load != UINT32_MAX) ++p->load;
        return 1;
    }
    unsigned slot, component;
    if (method >= 0x0B80 && method < 0x0C00) {
        slot = p->constant_load; component = ((method - 0x0B80) / 4) % 4;
        if (component == 3 && p->constant_load != UINT32_MAX) ++p->constant_load;
    } else if (method >= 0x0A20 && method < 0x0A30) {
        slot = 59; component = (method - 0x0A20) / 4;
    } else if (method >= 0x0AF0 && method < 0x0B00) {
        slot = 58; component = (method - 0x0AF0) / 4;
    } else return 0;
    if (slot < 192) memcpy(&p->constants[slot][component], &value, 4);
    return 1;
}

static inline int nv2a_vp_source(const uint32_t *t, unsigned which,
                                const float temp[13][4], const float input[16][4],
                                const float constants[192][4], int address, float out[4])
{
    unsigned mux, reg, negate, swizzle;
    if (which == 0) {
        mux = (t[2] >> 26) & 3; reg = t[2] >> 28;
        negate = (t[1] >> 8) & 1; swizzle = t[1] & 255;
    } else if (which == 1) {
        mux = (t[2] >> 11) & 3; reg = (t[2] >> 13) & 15;
        negate = (t[2] >> 25) & 1; swizzle = (t[2] >> 17) & 255;
    } else {
        mux = (t[3] >> 28) & 3; reg = ((t[2] & 3) << 2) | (t[3] >> 30);
        negate = (t[2] >> 10) & 1; swizzle = (t[2] >> 2) & 255;
    }
    const float *src;
    if (mux == 1 && reg < 13) src = temp[reg];
    else if (mux == 2) src = input[(t[1] >> 9) & 15];
    else if (mux == 3) {
        int slot=(int)((t[1]>>13)&255)+((t[3]&2)?address:0);
        /* Reject invalid guest indices, never index outside host storage.
         * Out-of-range NV2A read semantics are not claimed implemented. */
        if(slot<0 || slot>=192) return 0;
        src=constants[slot];
    }
    else return 0;
    for (unsigned j = 0; j < 4; ++j)
        out[j] = (negate ? -1.0f : 1.0f) * src[(swizzle >> (6 - 2*j)) & 3];
    return 1;
}
static inline void nv2a_vp_write(float dst[4], unsigned mask, const float value[4])
{
    for (unsigned j = 0; j < 4; ++j) if (mask & (8u >> j)) dst[j] = value[j];
}
static inline float nv2a_vp_multiply(float a, float b)
{
    /* NV2A defines zero times infinity/NaN as zero. */
    return a == 0 || b == 0 ? 0 : a*b;
}
static inline int nv2a_vp_run(const Nv2aVertexProgram *p, const float input[16][4],
                             Nv2aVertexOutput *out)
{
    float temp[13][4] = {{0}};
    int address=0;
    memset(out, 0, sizeof(*out));
    for (unsigned pc = p->start; pc < 136; ++pc) {
        if (p->valid[pc] != 15) return 0;
        const uint32_t *t = p->code[pc];
        unsigned mac = (t[1] >> 21) & 15, ilu = (t[1] >> 25) & 7;
        unsigned reg = (t[3] >> 20) & 15, omask = (t[3] >> 12) & 15;
        unsigned mmask = (t[3] >> 24) & 15, imask = (t[3] >> 16) & 15;
        float a[4] = {0}, b[4] = {0}, c[4] = {0}, mv[4] = {0}, iv[4] = {0};
        if (mac > 13 || ilu > 5 || (omask && !(t[3] & 0x800))) return 0;
        if (mac && !nv2a_vp_source(t, 0, temp, input, p->constants, address, a)) return 0;
        if (mac >= 2 && mac <= 12 && mac != 3 && !nv2a_vp_source(t, 1, temp, input, p->constants, address, b)) return 0;
        if ((ilu || mac == 3 || mac == 4) && !nv2a_vp_source(t, 2, temp, input, p->constants, address, c)) return 0;
        int next_address=address;
        if(mac==13) {
            /* NV_vertex_program ARL and EXP share floor semantics. Do not
             * import xemu's +0.001 rounding heuristic without evidence. */
            if(!isfinite(a[0]) || a[0]<-1048576 || a[0]>1048576) return 0;
            next_address=(int)floorf(a[0]);
            if(omask && !(t[3]&4)) return 0;
        }
        float dot = 0;
        if (mac == 5 || mac == 6 || mac == 7) {
            for (unsigned j = 0; j < (mac == 7 ? 4u : 3u); ++j)
                dot += nv2a_vp_multiply(a[j], b[j]);
            if (mac == 6) dot += b[3];
        }
        for (unsigned j = 0; j < 4; ++j) {
            switch (mac) {
            case 0: break;
            case 1: mv[j] = a[j]; break;
            case 2: mv[j] = nv2a_vp_multiply(a[j], b[j]); break;
            case 3: mv[j] = a[j] + c[j]; break;
            case 4: mv[j] = nv2a_vp_multiply(a[j], b[j]) + c[j]; break;
            case 5: case 6: case 7: mv[j] = dot; break;
            case 8: mv[j] = j == 0 ? 1 : j == 1 ? nv2a_vp_multiply(a[1], b[1]) : j == 2 ? a[2] : b[3]; break;
            case 9: mv[j] = fminf(a[j], b[j]); break;
            case 10: mv[j] = fmaxf(a[j], b[j]); break;
            case 11: mv[j] = a[j] < b[j] ? 1.0f : 0.0f; break;
            case 12: mv[j] = a[j] >= b[j] ? 1.0f : 0.0f; break;
            }
        }
        if (ilu == 1) memcpy(iv, c, sizeof(iv));
        else if (ilu==5) {
            float whole=floorf(c[0]);
            iv[0]=exp2f(whole);iv[1]=c[0]-whole;iv[2]=exp2f(c[0]);iv[3]=1;
        }
        else if (ilu) {
            float value = ilu == 4 ? 1.0f / sqrtf(fabsf(c[0])) : 1.0f / c[0];
            if (ilu == 3) value = copysignf(fminf(fmaxf(fabsf(value), 0x1p-64f), 0x1p64f), value);
            for (unsigned j = 0; j < 4; ++j) iv[j] = value;
        }
        /* All sources and both ALUs were evaluated before any writes. Paired
         * ILU writes R1; paired MAC cannot write R1. R12 aliases oPos. */
        address=next_address;
        if (mac && mac!=13 && !(ilu && reg == 1)) {
            if (mmask && reg >= 13) return 0;
            if (mmask) nv2a_vp_write(temp[reg], mmask, mv);
            if (reg == 12) out->mask[0] |= mmask;
        }
        if (ilu) {
            unsigned ir = mac ? 1 : reg;
            if (imask && ir >= 13) return 0;
            if (imask) nv2a_vp_write(temp[ir], imask, iv);
            if (ir == 12) out->mask[0] |= imask;
        }
        memcpy(out->reg[0], temp[12], sizeof(temp[12]));
        if (omask) {
            unsigned dest = (t[3] >> 3) & 15;
            nv2a_vp_write(out->reg[dest], omask, (t[3] & 4) ? iv : mv);
            out->mask[dest] |= omask;
        }
        memcpy(temp[12], out->reg[0], sizeof(temp[12]));
        if (t[3] & 1) {
            if (out->mask[0] != 15) return 0;
            for (unsigned j = 0; j < 4; ++j) if (!isfinite(out->reg[0][j])) return 0;
            return 1;
        }
    }
    return 0;
}
#endif
