/* Synthetic fixture only: exercise the actual guest thunk/handle/IOSB path. */
#include "kernel.h"
#include "xbox_memory_layout.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef void (*guest_fn)(void);
guest_fn recomp_lookup(uint32_t va) { (void)va; return NULL; }
guest_fn recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }
extern guest_fn recomp_lookup_kernel(uint32_t va);
extern RECOMP_TLS uint32_t g_eax, g_esp;
extern ptrdiff_t g_xbox_mem_offset;
static uint8_t *mem;
static int failures;
static const unsigned ordinals[] = {190, 202, 219, 189, 233, 186, 187, 197};
#define WORD(va) (*(uint32_t *)(mem + (va)))
static void check(int ok, const char *name) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) failures++;
}
static uint32_t invoke(unsigned ordinal, unsigned count, const uint32_t *args) {
    for (unsigned i = 0; i < sizeof(ordinals)/sizeof(*ordinals); i++) {
        if (ordinals[i] != ordinal) continue;
        WORD(0x20000) = 0;
        memcpy(mem + 0x20004, args, count * 4);
        g_esp = 0x20000;
        guest_fn fn = recomp_lookup_kernel(WORD(0x10000 + i * 4));
        if (!fn) abort();
        fn();
        check(g_esp == 0x20004 + count * 4, "stdcall stack balanced");
        return g_eax;
    }
    abort();
}
static uint32_t open_file(unsigned options, int use_open) {
    const uint32_t create[] = {0x30000, GENERIC_READ | SYNCHRONIZE,
        0x30100, 0x30400, 0, FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 1, options};
    const uint32_t open[] = {0x30000, GENERIC_READ | SYNCHRONIZE,
        0x30100, 0x30400,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, options};
    check(invoke(use_open ? 202 : 190, use_open ? 6 : 9,
                 use_open ? open : create) == 0, "guest file opens");
    return WORD(0x30000);
}
static void read_case(uint32_t file, uint32_t event, unsigned offset,
                      unsigned length, uint32_t expected_return,
                      uint32_t expected_final, unsigned expected_bytes) {
    const uint32_t clear[] = {event};
    const uint32_t args[] = {file, event, 0, 0, 0x30400, 0x30500, length, 0x30600};
    WORD(0x30600) = offset; WORD(0x30604) = 0;
    WORD(0x30400) = 0x103; WORD(0x30404) = 0xDEADBEEF;
    memset(mem + 0x30500, 0xCC, 16);
    if (event) invoke(186, 1, clear);
    check(invoke(219, 8, args) == expected_return, "read submission status");
    check(WORD(0x30400) == expected_final, "IOSB final status (not pending)");
    check(WORD(0x30404) == expected_bytes, "IOSB byte count");
    if (expected_bytes)
        check(!memcmp(mem + 0x30500, "abcdefgh" + offset, expected_bytes), "positioned payload");
    if (event) {
        const uint32_t wait[] = {event, 0, 0x30700};
        WORD(0x30700) = 0; WORD(0x30704) = 0;
        check(invoke(233, 3, wait) == 0, "completion event signaled");
        check(invoke(233, 3, wait) == 0x102, "completion event consumed once");
    }
}
int main(void) {
    char temp[MAX_PATH], root[MAX_PATH], fixture[MAX_PATH];
    setvbuf(stdout, NULL, _IONBF, 0);
    GetTempPathA(MAX_PATH, temp);
    snprintf(root, sizeof(root), "%sxbox-file-completion-%lu", temp, GetCurrentProcessId());
    if (!CreateDirectoryA(root, NULL)) return 10;
    snprintf(fixture, sizeof(fixture), "%s\\payload.bin", root);
    HANDLE host = CreateFileA(fixture, GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (host == INVALID_HANDLE_VALUE) return 11;
    DWORD written = 0;
    if (!WriteFile(host, "abcdefgh", 8, &written, NULL) || written != 8) return 12;
    CloseHandle(host);
    mem = VirtualAlloc(NULL, 16*1024*1024, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem) return 13;
    g_xbox_mem_offset = (ptrdiff_t)mem;
    for (unsigned i = 0; i < sizeof(ordinals)/sizeof(*ordinals); i++)
        WORD(0x10000 + 4*i) = 0x80000000u | ordinals[i];
    xbox_kernel_set_thunk_address(0x10000, sizeof(ordinals)/sizeof(*ordinals));
    xbox_kernel_bridge_init();
    xbox_path_init(root, root);
    strcpy((char *)mem + 0x30300, "D:\\payload.bin");
    WORD(0x30100) = 0; WORD(0x30104) = 0x30200; WORD(0x30108) = 0;
    *(uint16_t *)(mem + 0x30200) = (uint16_t)strlen((char *)mem + 0x30300);
    *(uint16_t *)(mem + 0x30202) = 32; WORD(0x30204) = 0x30300;
    const uint32_t create_event[] = {0x30800, 0, 1, 0};
    check(invoke(189, 4, create_event) == 0, "guest event opens");
    uint32_t event = WORD(0x30800);
    uint32_t async_file = open_file(0, 0);
    read_case(async_file, event, 0, 4, 0x103, 0, 4);
    read_case(async_file, event, 4, 8, 0x103, 0, 4);
    read_case(async_file, event, 8, 4, 0xC0000011, 0xC0000011, 0);
    read_case(async_file, 0, 2, 2, 0, 0, 2);
    uint32_t alert_file = open_file(XBOX_FILE_SYNCHRONOUS_IO_ALERT, 0);
    read_case(alert_file, event, 1, 3, 0, 0, 3);
    uint32_t sync_file = open_file(XBOX_FILE_SYNCHRONOUS_IO_NONALERT, 1);
    read_case(sync_file, event, 0, 4, 0, 0, 4);
    uint32_t async_open = open_file(0, 1);
    read_case(async_open, event, 3, 3, 0x103, 0, 3);
    const uint32_t duplicate[] = {async_file, 0x30900, 2};
    check(invoke(197, 3, duplicate) == 0, "duplicate guest file");
    uint32_t duplicated = WORD(0x30900);
    read_case(duplicated, event, 0, 4, 0x103, 0, 4);
    const uint32_t handles[] = {async_file, alert_file, sync_file, async_open, duplicated, event};
    for (unsigned i = 0; i < sizeof(handles)/sizeof(*handles); i++) invoke(187, 1, &handles[i]);
    /* Runtime retains closed handles; share-delete permits fixture cleanup. */
    check(DeleteFileA(fixture) != 0, "remove synthetic fixture");
    /* xbox_path_init creates these empty directories and sparse test disks. */
    for (unsigned i = 0; i < 6; i++) {
        snprintf(fixture, sizeof(fixture), "%s\\Partition%u.img", root, i);
        check(DeleteFileA(fixture) != 0, "remove synthetic partition");
    }
    const char *dirs[] = {"TitleData", "UserData", "Cache", "SystemData"};
    for (unsigned i = 0; i < 4; i++) {
        snprintf(fixture, sizeof(fixture), "%s\\%s", root, dirs[i]);
        check(RemoveDirectoryA(fixture) != 0, "remove synthetic save directory");
    }
    check(RemoveDirectoryA(root) != 0, "remove fixture directory");
    VirtualFree(mem, 0, MEM_RELEASE);
    printf("%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
