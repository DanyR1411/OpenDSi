// FastDSi ARM7 core. Clean-room code.
// Jobs: input, RTC, Wi-Fi (DSWiFi), heartbeat, crash record, boot handoff.
#include <nds.h>
#include <dswifi7.h>
#include <stddef.h>
#include <string.h>

#include "../../common/fdsi_shared.h"

// Boot stub in boot7.s. Position independent. Runs from VRAM.
extern const uint8_t boot7_stub_start[];
extern const uint8_t boot7_stub_end[];

// The asm stub reads these offsets. Keep them in sync with boot7.s.
_Static_assert(offsetof(fdsi_mbox_t, boot_state) == 84, "boot_state");
_Static_assert(offsetof(fdsi_mbox_t, arm7_src) == 88, "arm7_src");
_Static_assert(offsetof(fdsi_mbox_t, arm7_entry) == 100, "arm7_entry");
_Static_assert(offsetof(fdsi_mbox_t, arm7i_len) == 112, "arm7i_len");

#define ARM7_STUB_ADDR 0x06000000u   // VRAM C, mapped to ARM7 by ARM9

static volatile bool exit_loop = false;
static volatile bool boot_request = false;
static volatile bool crash_request = false;

static void power_button_cb(void)
{
    exit_loop = true;
}

static void vblank_handler(void)
{
    inputGetAndSend();
    // DSWiFi needs this each frame: it moves data between ARM7 and ARM9.
    // Without it a scan reports 0 networks (found by bisect, 2026-11-25).
    Wifi_Update();
    fdsi_mbox_t *m = FDSI_MBOX;
    m->arm7_heartbeat++;
}

static void fdsi_fifo_handler(u32 value, void *userdata)
{
    (void)userdata;
    switch (value) {
    case FDSI_CMD_PING:
        fifoSendValue32(FDSI_FIFO, FDSI_MBOX->arm7_heartbeat);
        break;
    case FDSI_CMD_BOOT:
        boot_request = true;
        break;
    case FDSI_CMD_CRASHTEST:
        crash_request = true;
        break;
    default:
        break;
    }
}

// The ARM7 exception handler. It records registers in the mailbox.
// The ARM9 watchdog reads the record and writes CRASH.LOG.
static void arm7_exception_handler(void)
{
    fdsi_mbox_t *m = FDSI_MBOX;
    for (int i = 0; i < 16; i++)
        m->arm7_regs[i] = (uint32_t)exceptionRegisters[i];
    m->arm7_regs[16] = getCPSR();
    m->arm7_spsr = 0xFFFFFFFFu;   // not captured on ARM7 (see ARCHITECTURE.md)
    m->arm7_crash_valid = 0xC7A5C7A5u;
    while (1)
        ;
}

static void do_boot_handoff(void)
{
    // Stop the RTC timer and all IRQ sources before we leave libnds.
    REG_IME = 0;
    REG_IE = 0;
    REG_IF = ~0u;

    size_t len = (size_t)(boot7_stub_end - boot7_stub_start);
    volatile uint32_t *dst = (volatile uint32_t *)ARM7_STUB_ADDR;
    const uint32_t *src = (const uint32_t *)boot7_stub_start;
    for (size_t i = 0; i < (len + 3) / 4; i++)
        dst[i] = src[i];

    void (*stub)(uint32_t) = (void (*)(uint32_t))ARM7_STUB_ADDR;
    stub((uint32_t)FDSI_MBOX);
    while (1)
        ;
}

int main(void)
{
    enableSound();
    readUserSettings();
    ledBlink(0);
    touchInit();
    irqInit();
    fifoInit();

    installWifiFIFO();
    installSoundFIFO();
    installSystemFIFO();
    if (isDSiMode())
        installCameraFIFO();

    setExceptionHandler(arm7_exception_handler);

    fifoSetValue32Handler(FDSI_FIFO, fdsi_fifo_handler, NULL);

    initClockIRQTimer(LIBNDS_DEFAULT_TIMER_RTC);

    irqSet(IRQ_VBLANK, vblank_handler);
    irqEnable(IRQ_VBLANK);

    setPowerButtonCB(power_button_cb);

    while (!exit_loop) {
        if (boot_request)
            do_boot_handoff();
        if (crash_request) {
            crash_request = false;
            // Execute an undefined ARM instruction to test the handler.
            __builtin_trap();
        }
        const uint16_t key_mask = KEY_SELECT | KEY_START | KEY_L | KEY_R;
        uint16_t keys_pressed = ~REG_KEYINPUT;
        if ((keys_pressed & key_mask) == key_mask)
            exit_loop = true;
        swiWaitForVBlank();
    }
    return 0;
}
