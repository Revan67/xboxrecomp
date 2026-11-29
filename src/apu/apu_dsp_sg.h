/* MCPX scratch/frame scatter-gather transport. This does NOT execute DMA
 * descriptors or DSP instructions and is not yet connected to the DSP stub.
 * Caller supplies an audited physical-address resolver: never infer backing
 * by masking CPU addresses. Binding lifetime must span the entire call.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t *(*McpxDspResolve)(void *opaque, uint32_t physical,
                                  size_t length, bool write);
typedef struct McpxDspSegment {
    uint8_t *host;
    size_t length;
} McpxDspSegment;

/* max_sge is an inclusive index, not an entry count. Descriptor stride is
 * eight bytes; word zero gives the payload page address. Transfer lengths and
 * logical scratch offsets are bytes, unlike DSP internal word addresses.
 * Preflight every segment before copying. Failed resolution never writes
 * partial payload or reports completion. No guest register is advanced here.
 */
static inline bool mcpx_dsp_sg_transfer(McpxDspResolve resolve, void *opaque,
                                       uint32_t table, uint32_t max_sge,
                                       uint32_t offset, uint8_t *buffer,
                                       size_t length, bool write)
{
    if (!length) return true;
    /* Bound temporary metadata to the Xbox RAM size. This is an explicit
     * adapter limit, not a fabricated hardware DMA completion. */
    if (!resolve || !buffer || length > 0x4000000 ||
        (uint64_t)offset + length > UINT64_C(0x100000000)) return false;
    size_t count = ((offset & 4095u) + length + 4095u) / 4096u;
    McpxDspSegment *segments = malloc(count * sizeof(*segments));
    if (!segments) return false;
    uint64_t pos = offset;
    size_t remaining = length;
    bool valid = true;
    for (size_t i = 0; i < count; ++i) {
        uint64_t page = pos / 4096u;
        uint64_t descriptor = (uint64_t)table + page * 8u;
        unsigned in_page = (unsigned)pos & 4095u;
        size_t chunk = 4096u - in_page;
        if (chunk > remaining) chunk = remaining;
        if (page > max_sge || descriptor + 8 > UINT64_C(0x100000000)) {
            valid = false; break;
        }
        uint8_t *entry = resolve(opaque, (uint32_t)descriptor, 8, false);
        if (!entry) { valid = false; break; }
        uint32_t base = (uint32_t)entry[0] | ((uint32_t)entry[1] << 8) |
                        ((uint32_t)entry[2] << 16) | ((uint32_t)entry[3] << 24);
        uint64_t physical = (uint64_t)base + in_page;
        if (physical + chunk > UINT64_C(0x100000000)) { valid = false; break; }
        segments[i].host = resolve(opaque, (uint32_t)physical, chunk, write);
        segments[i].length = chunk;
        if (!segments[i].host) { valid = false; break; }
        pos += chunk; remaining -= chunk;
    }
    if (valid) {
        size_t copied = 0;
        for (size_t i = 0; i < count; ++i) {
            if (write) memcpy(segments[i].host, buffer + copied, segments[i].length);
            else memcpy(buffer + copied, segments[i].host, segments[i].length);
            copied += segments[i].length;
        }
    }
    free(segments);
    return valid;
}

/* In-range circular scratch only. Preflight every wrapped/page segment before
 * modifying any payload, including a failure after an earlier wrap. The caller
 * owns a separate staging buffer, backing lifetime and serialization. Byte
 * wrapping is independent of DSP word/container alignment. Unsupported initial
 * offsets fail; they are never clamped. No DMA status or descriptor is written.
 */
static inline bool mcpx_dsp_sg_ring_transfer(McpxDspResolve resolve, void *opaque,
                                            uint32_t table, uint32_t max_sge,
                                            uint32_t base, uint32_t size,
                                            uint32_t offset, uint8_t *buffer,
                                            size_t length, bool write,
                                            uint32_t *next_offset)
{
    /* 64 KiB is an explicit diagnostic allocation bound, larger than all
     * supported contiguous DSP memory spans, not a hardware transfer limit. */
    if (!resolve || !buffer || !next_offset || !size || offset >= size ||
        !length || length > 0x10000 ||
        (uint64_t)base + size > UINT64_C(0x100000000)) return false;
    McpxDspSegment *segments = malloc(length * sizeof(*segments));
    if (!segments) return false;
    size_t count = 0, remaining = length;
    uint32_t pos = offset;
    bool valid = true;
    while (remaining) {
        uint64_t address = (uint64_t)base + pos;
        uint64_t page = address / 4096u;
        uint64_t descriptor = (uint64_t)table + page * 8u;
        unsigned in_page = (unsigned)address & 4095u;
        size_t chunk = size - pos;
        if (chunk > 4096u - in_page) chunk = 4096u - in_page;
        if (chunk > remaining) chunk = remaining;
        if (page > max_sge || descriptor + 8 > UINT64_C(0x100000000)) {
            valid = false; break;
        }
        uint8_t *entry = resolve(opaque, (uint32_t)descriptor, 8, false);
        if (!entry) { valid = false; break; }
        uint32_t physical_base = (uint32_t)entry[0] | ((uint32_t)entry[1] << 8) |
            ((uint32_t)entry[2] << 16) | ((uint32_t)entry[3] << 24);
        uint64_t physical = (uint64_t)physical_base + in_page;
        if (physical + chunk > UINT64_C(0x100000000)) { valid = false; break; }
        uint8_t *host = resolve(opaque, (uint32_t)physical, chunk, write);
        if (!host) { valid = false; break; }
        segments[count].host = host;
        segments[count++].length = chunk;
        remaining -= chunk;
        pos += (uint32_t)chunk;
        if (pos == size) pos = 0;
    }
    if (valid) {
        size_t copied = 0;
        for (size_t i = 0; i < count; ++i) {
            if (write) memcpy(segments[i].host, buffer + copied, segments[i].length);
            else memcpy(buffer + copied, segments[i].host, segments[i].length);
            copied += segments[i].length;
        }
        *next_offset = pos;
    }
    free(segments);
    return valid;
}
