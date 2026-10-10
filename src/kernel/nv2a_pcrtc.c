#include "nv2a_pcrtc.h"
#if defined(_WIN32) && defined(_WIN64)
#include <windows.h>
#include <string.h>
#include "nv2a_store_decode.h"

#define PCRTC_PAGE 0x600000u
#define INTR 0x100u
#define ENABLE 0x140u
#define PMC_PCRTC (1u << 24)
static HANDLE mapping;
static uint8_t *guest, *device;
static void *handler;
static SRWLOCK state_lock = SRWLOCK_INIT;

static void update_irq(void)
{
    uint32_t pending = *(uint32_t *)(device + PCRTC_PAGE + INTR);
    uint32_t enabled = *(uint32_t *)(device + PCRTC_PAGE + ENABLE);
    volatile LONG *master = (volatile LONG *)(device + INTR);
    if (pending & enabled)
        InterlockedOr(master, PMC_PCRTC);
    else
        InterlockedAnd(master, ~PMC_PCRTC);
}

static LONG CALLBACK pcrtc_write(PEXCEPTION_POINTERS ep)
{
    uintptr_t address, offset;
    unsigned width, length;
    uint64_t value;
    PCONTEXT c = ep->ContextRecord;
    uint64_t regs[16];
    if (!guest || ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION
            || ep->ExceptionRecord->NumberParameters < 2
            || ep->ExceptionRecord->ExceptionInformation[0] != 1)
        return EXCEPTION_CONTINUE_SEARCH;
    address = ep->ExceptionRecord->ExceptionInformation[1];
    if (address < (uintptr_t)guest + PCRTC_PAGE
            || address >= (uintptr_t)guest + PCRTC_PAGE + 0x1000)
        return EXCEPTION_CONTINUE_SEARCH;
    regs[0]=c->Rax; regs[1]=c->Rcx; regs[2]=c->Rdx; regs[3]=c->Rbx;
    regs[4]=c->Rsp; regs[5]=c->Rbp; regs[6]=c->Rsi; regs[7]=c->Rdi;
    regs[8]=c->R8; regs[9]=c->R9; regs[10]=c->R10; regs[11]=c->R11;
    regs[12]=c->R12; regs[13]=c->R13; regs[14]=c->R14; regs[15]=c->R15;
    if (!nv2a_decode_store((const uint8_t *)c->Rip, 15, regs, &value, &width, &length))
        return EXCEPTION_CONTINUE_SEARCH;
    offset = address - (uintptr_t)guest - PCRTC_PAGE;
    if (offset + width > 0x1000) return EXCEPTION_CONTINUE_SEARCH;
    AcquireSRWLockExclusive(&state_lock);
    /* Each written byte of INTR is W1C; other registers retain their existing
     * memory-backed behavior. No writable interval is exposed to the guest. */
    for (unsigned i = 0; i < width; i++) {
        uint8_t *dest = device + PCRTC_PAGE + offset + i;
        uint8_t byte = (uint8_t)(value >> (i * 8));
        if (offset+i >= INTR && offset+i < INTR+4) *dest &= (uint8_t)~byte;
        else *dest = byte;
    }
    update_irq();
    ReleaseSRWLockExclusive(&state_lock);
    c->Rip += length;
    return EXCEPTION_CONTINUE_EXECUTION;
}

void *xbox_Nv2aCreateAperture(uintptr_t address, size_t size)
{
    DWORD old;
    if (guest || size < PCRTC_PAGE + 0x1000 || size > 0xFFFFFFFFu) return NULL;
    mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                                 (DWORD)size, NULL);
    if (!mapping) return NULL;
    guest = MapViewOfFileEx(mapping, FILE_MAP_ALL_ACCESS, 0, 0, size, (void *)address);
    device = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (!guest || !device) goto fail;
    handler = AddVectoredExceptionHandler(1, pcrtc_write);
    if (!handler || !VirtualProtect(guest + PCRTC_PAGE, 0x1000, PAGE_READONLY, &old))
        goto fail;
    return guest;
fail:
    xbox_Nv2aDestroyAperture();
    return NULL;
}

void xbox_Nv2aDestroyAperture(void)
{
    if (handler) RemoveVectoredExceptionHandler(handler);
    handler = NULL;
    if (guest) UnmapViewOfFile(guest);
    if (device) UnmapViewOfFile(device);
    guest = device = NULL;
    if (mapping) CloseHandle(mapping);
    mapping = NULL;
}

int xbox_Nv2aPcrtcActive(void) { return guest && handler; }
int xbox_Nv2aRaiseVblank(void)
{
    int asserted;
    if (!xbox_Nv2aPcrtcActive()) return 0;
    AcquireSRWLockExclusive(&state_lock);
    *(uint32_t *)(device + PCRTC_PAGE + INTR) |= 1u;
    update_irq();
    asserted = !!(*(uint32_t *)(device + INTR) & PMC_PCRTC);
    ReleaseSRWLockExclusive(&state_lock);
    return asserted;
}
#else
void *xbox_Nv2aCreateAperture(uintptr_t address, size_t size)
{ (void)address; (void)size; return NULL; }
void xbox_Nv2aDestroyAperture(void) {}
int xbox_Nv2aPcrtcActive(void) { return 0; }
int xbox_Nv2aRaiseVblank(void) { return 0; }
#endif
