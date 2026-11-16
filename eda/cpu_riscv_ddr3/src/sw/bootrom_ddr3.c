// SD-boot bootrom for the Tang Primer 20K (DDR3) build.
//
// Runs from the 8 KiB BSRAM at reset (Core START_ADDR = 0x0000). It:
//   1. waits for the DDR3 controller (Ddr3Ctrl) init_done and reports the
//      auto-calibration result (STATUS.cal_ok / cal_fail, RD_CAL);
//   2. brings up the microSD card in native 4-bit SD mode and streams a
//      boot image (OpenSBI fw_payload + DTB, see tools/mksdimage.py) from
//      block 0 into DDR3 at 0x8000_0000;
//   3. jumps to the image entry with a0 = 0 (hartid), a1 = DTB address.
//
// If the SD boot fails at any step it falls back to the classic UART
// loader (same "LOAD"+<le32 len>+<bytes> protocol as the Nano 9K bootrom),
// loading a <=4 KiB program at 0x0000 and jumping there — so `make
// user_ddr3-load` and other UART tools keep working on this bootrom.
//
// Memory layout (link.ld, shared with the Nano 9K bootrom):
//   0x0000-0x000F : .isr_vector (reset vector: j _boot_start)
//   0x0010-0x0FFF : UART-load destination for the fallback path
//   0x1000-0x1FFF : bootrom .text/.rodata/.data/.bss + stack

#include <stdint.h>
#include "uart16550.h"
#include "sdcard_sd.h"
#include "ddr3_dlycal.h"

// ---- memory-mapped registers ------------------------------------------
static volatile uint32_t *const REG_GPIO_OUT      = (volatile uint32_t *)0xA0000000u;
static volatile uint32_t *const REG_SYSINFO_CYCLE = (volatile uint32_t *)0xA0002000u;
static volatile uint32_t *const REG_SYSINFO_FREQ  = (volatile uint32_t *)0xA0002004u;

// Seconds to wait for a UART "LOAD" at boot before falling through to SD
// boot — lets `make user_ddr3-load` etc. run without ejecting the card.
#define UART_WINDOW_SECONDS 3u

#define DDR3_BASE      0x80000000u
#define DDR3_CTL       0xA0007000u
#define REG_DDR_STATUS (*(volatile uint32_t *)(DDR3_CTL + 0x00))
#define REG_DDR_RD_CAL (*(volatile uint32_t *)(DDR3_CTL + 0x04))

// ---- reset / startup --------------------------------------------------
extern void __attribute__((naked))
__attribute__((section(".isr_vector"))) isr_vector(void)
{
    asm volatile ("j _boot_start");
}

void __attribute__((noreturn)) main(void);
extern uint32_t _bss_start;
extern uint32_t _bss_end;

extern void __attribute__((naked)) _boot_start(void)
{
    asm volatile ("la sp, ramend");
    asm volatile ("addi sp, sp, -4");
    for (volatile uint32_t *b = &_bss_start; b < &_bss_end; b++) {
        *b = 0;
    }
    main();
}

// ---- UART helpers -----------------------------------------------------
static void uart_putc(char c) { uart16550_putc(c); }
static void uart_puts(const char *s) { while (*s) uart_putc(*s++); }
static void uart_puthex(uint32_t v, int digits)
{
    for (int i = digits - 1; i >= 0; i--) {
        uint32_t d = (v >> (4 * i)) & 0xF;
        uart_putc(d < 10 ? (char)('0' + d) : (char)('a' + d - 10));
    }
}

static uint8_t uart_getc(void)
{
    for (;;) {
        int rx = uart16550_getc_nb();
        if (rx >= 0) {
            return (uint8_t)(rx & 0xffu);
        }
    }
}

static uint32_t uart_get_u32_le(void)
{
    uint32_t v = (uint32_t)uart_getc();
    v |= ((uint32_t)uart_getc()) << 8;
    v |= ((uint32_t)uart_getc()) << 16;
    v |= ((uint32_t)uart_getc()) << 24;
    return v;
}

// ---- jump into the loaded image (a0 = hartid 0, a1 = dtb) --------------
static void __attribute__((noreturn)) boot_jump(uint32_t entry, uint32_t arg1)
{
    asm volatile (
        "mv   a1, %1\n"
        "li   a0, 0\n"
        "jr   %0\n"
        :: "r"(entry), "r"(arg1) : "a0", "a1", "memory");
    __builtin_unreachable();
}

// SD boot progress: one dot per segment start, printed once here.
static void sd_progress(uint32_t seg, uint32_t done, uint32_t total)
{
    if (done == 0u) {
        uart_puts("\r\n  seg "); uart_puthex(seg, 1); uart_puts(": "); uart_puthex(total, 4); uart_puts(" blk ");
    }
    uart_putc('.');
}

// Wait for the DDR3 controller, then centre the read eye with the DQ
// input delay (ddr3_dlycal.h). Runs before the UART window so programs
// loaded over UART (user_ethload -> Linux) get the same calibration.
static void ddr3_setup(void)
{
    for (uint32_t i = 0; i < 20000000u && !(REG_DDR_STATUS & 1u); i++) { }
    if ((REG_DDR_STATUS & 3u) != 3u) {
        return;
    }
    struct dlycal_res c;
    ddr3_dlycal(&c);
    uart_puts("[boot] DQ delay "); uart_puthex((uint32_t)c.d, 2);
    uart_puts(" (edges e "); uart_puthex((uint32_t)c.de[0], 2); uart_putc('/'); uart_puthex((uint32_t)c.dl[0], 2);
    uart_puts(" o "); uart_puthex((uint32_t)c.de[1], 2); uart_putc('/'); uart_puthex((uint32_t)c.dl[1], 2);
    uart_puts(" k "); uart_puthex((uint32_t)c.k, 2);
    uart_puts(", scan "); uart_puthex(c.r0, 8); uart_puts(" -> "); uart_puthex(c.rf, 8);
    uart_puts(") RD_CAL="); uart_puthex(REG_DDR_RD_CAL, 8); uart_puts("\r\n");
}

// Try to boot Linux from the microSD. Returns only if it fails.
static void try_sd_boot(void)
{
    uart_puts("[boot] DDR3 init...");
    // Bounded wait so a missing / dead controller can't hang forever.
    for (uint32_t i = 0; i < 200000000u; i++) {
        if (REG_DDR_STATUS & 1u) {
            break;
        }
    }
    uint32_t st = REG_DDR_STATUS;
    if (!(st & 1u)) {
        uart_puts(" timeout\r\n");
        return;
    }
    uart_puts(" ok  STATUS="); uart_puthex(st, 8);
    uart_puts(st & 2u ? " (cal ok)" : (st & 4u ? " (cal FAIL, defaults)" : " (no cal)"));
    uart_puts(" RD_CAL="); uart_puthex(REG_DDR_RD_CAL, 8); uart_puts("\r\n");

    uart_puts("[boot] SD init (4-bit)...");
    // Native SD: init at ~200 kHz (clkdiv 64), bulk transfer at ~6.75 MHz
    // (clkdiv 1). Drop the fast divider to 0 (~13.5 MHz) to go faster if
    // the wiring allows.
    int rc = sd4_init(64, 1);
    if (rc != 0) {
        uart_puts(" fail rc="); uart_puthex((uint32_t)rc, 1); uart_puts("\r\n");
        return;
    }
    uart_puts(sd4_hc ? " ok (SDHC/SDXC)" : " ok (SDSC)");
    uart_puts("\r\n[boot] loading image from SD");

    uint32_t entry = 0, arg1 = 0;
    rc = sd4_boot_load(0, &entry, &arg1, sd_progress);
    if (rc != 0) {
        uart_puts("\r\n[boot] SD image load failed, step="); uart_puthex((uint32_t)rc, 1);
        uart_puts("\r\n");
        return;
    }
    uart_puts("\r\n[boot] entry="); uart_puthex(entry, 8);
    uart_puts(" a1="); uart_puthex(arg1, 8);
    uart_puts(" sd_retries="); uart_puthex(sd4_retry_count, 4);
    uart_puts("  jumping\r\n");
    boot_jump(entry, arg1);
}

// ---- UART fallback loader (load <=4 KiB at 0x0000 and jump) ------------
#define USER_LOAD_ADDR 0x00000000u
#define USER_LOAD_SIZE 0x00001000u

static int uart_service(void)
{
    static const char MAGIC[4] = {'L', 'O', 'A', 'D'};
    static uint32_t magic_idx = 0;

    int rx = uart16550_getc_nb();
    if (rx < 0) {
        return 0;
    }
    char c = (char)(rx & 0xffu);
    if (c == MAGIC[magic_idx]) {
        magic_idx++;
        if (magic_idx < 4u) {
            return 0;
        }
        magic_idx = 0;
        uart_puts("\r\nREADY\r\n");
        uint32_t length = uart_get_u32_le();
        if (length == 0u || length > USER_LOAD_SIZE) {
            uart_puts("ERR\r\n");
            return 0;
        }
        volatile uint8_t *dst = (volatile uint8_t *)USER_LOAD_ADDR;
        for (uint32_t i = 0; i < length; i++) {
            dst[i] = uart_getc();
        }
        uart_puts("OK\r\n");
        return 1;
    }
    magic_idx = 0;
    uart_putc(c);
    return 0;
}

void __attribute__((noreturn)) main(void)
{
    uart_puts("\r\nriscv-veryl DDR3 bootrom (SD boot)\r\n");
    ddr3_setup();

    // UART-LOAD window: for a few seconds, accept a "LOAD" over UART and
    // jump straight to the uploaded program. This lets user programs be
    // loaded without ejecting the SD card (which the SD-boot path below
    // would otherwise use). Send "LOAD" within the window (uart_load.py
    // retries), else SD boot proceeds.
    uart_puts("[boot] send LOAD within ");
    uart_putc((char)('0' + UART_WINDOW_SECONDS));
    uart_puts("s for UART loader, else SD boot\r\n");
    uint32_t t0  = *REG_SYSINFO_CYCLE;
    uint32_t win = *REG_SYSINFO_FREQ * UART_WINDOW_SECONDS;
    while ((*REG_SYSINFO_CYCLE - t0) < win) {
        if (uart_service()) {
            void (*entry)(void) = (void (*)(void))USER_LOAD_ADDR;
            entry();
        }
    }

    // No UART load requested: attempt an SD boot; on any failure fall
    // through to the UART loader so the board is still usable over serial.
    try_sd_boot();

    uart_puts("[boot] UART loader active: send \"LOAD\"+<le32 len>+<bytes> for a <=4 KiB program at 0x0000\r\n");
    uint32_t led = 1;
    uint32_t spin = 0;
    for (;;) {
        if (uart_service()) {
            void (*entry)(void) = (void (*)(void))USER_LOAD_ADDR;
            entry();
        }
        if (++spin >= 400000u) {
            spin = 0;
            led = ((led << 1) | (led >> 5)) & 0x3fu;
            *REG_GPIO_OUT = led;
        }
    }
}
