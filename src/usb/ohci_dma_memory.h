/* Explicit runtime contiguous-bank backing for OHCI DMA, not CPU low RAM.
 * The caller supplies the bank; never infer coherence between separate banks.
 */
#ifndef OHCI_DMA_MEMORY_H
#define OHCI_DMA_MEMORY_H
#include <stddef.h>
#include <stdint.h>

static inline uint8_t *ohci_dma_memory(uint8_t *bank, size_t bank_size,
                                     uint32_t address, uint32_t length)
{
    uint32_t physical = address;
    /* Preserve the runtime's existing acceptance of contiguous guest aliases. */
    if (physical >= 0x80000000u && physical < 0x84000000u)
        physical -= 0x80000000u;
    if (!bank || !physical || physical >= 0x04000000u ||
        (uint64_t)physical + length > 0x04000000u ||
        physical > bank_size || length > bank_size - physical)
        return NULL;
    return bank + physical;
}
/* A caller-proven loaded-section payload belongs to low RAM. No content-based
 * fallback: zero-filled image buffers are still owned by that section. */
static inline uint8_t *ohci_dma_payload(uint8_t *low, size_t low_size,
                                      uint8_t *bank, size_t bank_size,
                                      uint32_t address, uint32_t length,
                                      int loaded_image_span)
{
    if (loaded_image_span) {
        if (!low || !address || address >= 0x04000000u ||
            (uint64_t)address + length > 0x04000000u ||
            address > low_size || length > low_size - address)
            return NULL;
        return low + address;
    }
    return ohci_dma_memory(bank, bank_size, address, length);
}
#endif
