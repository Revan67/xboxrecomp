#include <stdio.h>
#include <string.h>
#include "usb_gamepad.h"
#include "ohci_irq_guard.h"
#include "ohci_dma_memory.h"
#include "xinput_xbox.h"

static XBOX_INPUT_STATE input;
static DWORD input_result;
static unsigned checks, failures;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)
DWORD xbox_InputGetState(DWORD port, XBOX_INPUT_STATE *out)
{
    CHECK(port == 0);
    if (!input_result) *out = input;
    return input_result;
}

int main(void)
{
    uint8_t low_bank[64] = {0}, dma_bank[64] = {0};
    dma_bank[16] = 0x91;
    CHECK(ohci_dma_memory(dma_bank, sizeof(dma_bank), 16, 4) == dma_bank + 16);
    CHECK(ohci_dma_memory(dma_bank, sizeof(dma_bank), 0x80000010, 4) == dma_bank + 16);
    CHECK(*ohci_dma_memory(dma_bank, sizeof(dma_bank), 16, 1) == 0x91);
    *ohci_dma_memory(dma_bank, sizeof(dma_bank), 17, 1) = 0xA5;
    CHECK(dma_bank[17] == 0xA5 && low_bank[17] == 0);
    CHECK(ohci_dma_memory(dma_bank, sizeof(dma_bank), 60, 4) == dma_bank + 60);
    CHECK(!ohci_dma_memory(dma_bank, sizeof(dma_bank), 61, 4));
    CHECK(!ohci_dma_memory(dma_bank, sizeof(dma_bank), 0x8000003D, 4));
    CHECK(!ohci_dma_memory(dma_bank, sizeof(dma_bank), 0xFFFFFFFF, 4));
    CHECK(!ohci_dma_memory(dma_bank, sizeof(dma_bank), 16, 0xFFFFFFFF));
    CHECK(!ohci_dma_memory(dma_bank, sizeof(dma_bank), 0, 4));
    CHECK(!ohci_dma_memory(NULL, sizeof(dma_bank), 16, 4));
    CHECK(!ohci_dma_memory(dma_bank, 0, 16, 4));
    CHECK(!ohci_dma_memory(dma_bank, sizeof(dma_bank), 0x84000000, 4));
    CHECK(ohci_dma_payload(low_bank, 64, dma_bank, 64, 16, 8, 1) == low_bank + 16);
    CHECK(ohci_dma_payload(low_bank, 64, dma_bank, 64, 16, 8, 0) == dma_bank + 16);
    CHECK(ohci_dma_payload(low_bank, 64, dma_bank, 64, 0x80000010, 8, 0) == dma_bank + 16);
    CHECK(!ohci_dma_payload(NULL, 64, dma_bank, 64, 16, 8, 1));
    CHECK(!ohci_dma_payload(low_bank, 64, dma_bank, 64, 63, 8, 1));
    CHECK(!ohci_dma_payload(low_bank, 64, dma_bank, 64, 0x80000010, 8, 1));
    CHECK(!ohci_dma_payload(low_bank, 64, dma_bank, 64, 16, 0xFFFFFFFF, 1));
    uint8_t device_prefix[8] = {18, 1, 0x10, 1, 0, 0, 0, 8};
    memcpy(ohci_dma_payload(low_bank, 64, dma_bank, 64, 32, 8, 1), device_prefix, 8);
    CHECK(memcmp(low_bank + 32, device_prefix, 8) == 0);
    for (unsigned i = 32; i < 40; ++i) CHECK(dma_bank[i] == 0);
    uint8_t report[24], held[20];
    memset(report, 0xCD, sizeof(report));
    CHECK(usb_gamepad_report(report, 19) == 0);
    for (unsigned i = 0; i < sizeof(report); ++i) CHECK(report[i] == 0xCD);
    for (unsigned buttons = 0; buttons < 256; ++buttons) {
        input.Gamepad.wButtons = (WORD)buttons;
        for (unsigned i = 0; i < 8; ++i) input.Gamepad.bAnalogButtons[i] = (BYTE)(buttons + i);
        input.Gamepad.sThumbLX = -32768;
        input.Gamepad.sThumbLY = 32767;
        input.Gamepad.sThumbRX = -1;
        input.Gamepad.sThumbRY = 0x1234;
        CHECK(usb_gamepad_report(report, sizeof(report)) == 20);
        CHECK(report[0] == 0 && report[1] == 20);
        CHECK(report[2] == buttons && report[3] == 0);
        for (unsigned i = 0; i < 8; ++i) CHECK(report[4+i] == (BYTE)(buttons+i));
        CHECK(report[12] == 0 && report[13] == 0x80);
        CHECK(report[14] == 0xFF && report[15] == 0x7F);
        CHECK(report[16] == 0xFF && report[17] == 0xFF);
        CHECK(report[18] == 0x34 && report[19] == 0x12);
        for (unsigned i = 20; i < sizeof(report); ++i) CHECK(report[i] == 0xCD);
    }
    memcpy(held, report, 20);
    CHECK(usb_gamepad_report(report, sizeof(report)) == 20);
    CHECK(memcmp(held, report, 20) == 0); /* Held state does not become an edge. */
    memset(&input, 0, sizeof(input));
    CHECK(usb_gamepad_report(report, sizeof(report)) == 20);
    for (unsigned i = 2; i < 20; ++i) CHECK(report[i] == 0);
    memset(&input, 0xFF, sizeof(input));
    input_result = ERROR_DEVICE_NOT_CONNECTED;
    CHECK(usb_gamepad_report(report, sizeof(report)) == 20);
    for (unsigned i = 2; i < 20; ++i) CHECK(report[i] == 0);

    UsbSetup descriptor = {0x80, 6, 0x0100, 0, 18};
    CHECK(usb_gamepad_control(&descriptor, report, sizeof(report)) == 18);
    CHECK(report[0] == 18 && report[1] == 1);
    descriptor.wLength = 8;
    CHECK(usb_gamepad_control(&descriptor, report, sizeof(report)) == 8);
    descriptor.wValue = 0x0300;
    CHECK(usb_gamepad_control(&descriptor, report, sizeof(report)) == -1);

    OhciIrqGuard guard = {0};
    for (unsigned i = 0; i < 1000; ++i) {
        CHECK(!ohci_irq_guard_observe(&guard, 4, 0));
        CHECK(guard.repeats == 0); /* Same source, distinct acknowledged events. */
    }
    for (unsigned i = 0; i <= 200; ++i) CHECK(!ohci_irq_guard_observe(&guard, 4, 4));
    CHECK(ohci_irq_guard_observe(&guard, 4, 4));
    CHECK(!ohci_irq_guard_observe(&guard, 4, 0));
    CHECK(guard.repeats == 0 && guard.pending == 0);
    CHECK(!ohci_irq_guard_observe(&guard, 6, 2)); /* Partial acknowledgement. */
    CHECK(guard.pending == 2);
    CHECK(!ohci_irq_guard_observe(&guard, 4, 2)); /* Unrelated pending source. */
    CHECK(guard.pending == 0);
    CHECK(!ohci_irq_guard_observe(&guard, 2, 2));
    CHECK(!ohci_irq_guard_observe(&guard, 0, 0)); /* Idle breaks a streak. */
    CHECK(guard.pending == 0);
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
