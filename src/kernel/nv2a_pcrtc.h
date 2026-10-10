#ifndef NV2A_PCRTC_H
#define NV2A_PCRTC_H
#include <stdint.h>
#include <stddef.h>

/* Windows direct-memory aperture with synchronous PCRTC write semantics.
 * The guest view remains read-only on that page; device writes use an alias.
 * All guest execution must be stopped before Destroy. */
void *xbox_Nv2aCreateAperture(uintptr_t address, size_t size);
void xbox_Nv2aDestroyAperture(void);
int xbox_Nv2aPcrtcActive(void);
int xbox_Nv2aRaiseVblank(void);
/* Legacy acknowledgement must not erase source-owned interrupt bits. */
static inline uint32_t nv2a_poll_ack_mask(uint32_t offset, uint32_t mask,
                                          int pcrtc_owned)
{
    if (pcrtc_owned && offset == 0x600100u) return 0;
    if (pcrtc_owned && offset == 0x000100u)
        mask &= ~((1u << 24) | (1u << 12));
    return mask;
}
#endif
