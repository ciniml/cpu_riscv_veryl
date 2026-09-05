// Directed test for SpiMaster + the SD SPI card model (sim/sd/sd_spi_model.sv).
// Runs on the full Top (bootrom-style layout at 0x0000): initialise the
// SD card, read block 0, and check its 8-byte signature. Result is
// reported on GPIO OUT (0xA000_0000): 0x600D0000 pass, 0xBAD0_00xx fail
// (xx = failing step), matching the other Top directed tests.
//
// The SD image (sim/sd, test_spi loads spi_sd.hex) must have block 0
// begin with the ASCII bytes "SDOKSDOK".
//
// Build:
//   ${RISCV}/bin/riscv64-unknown-elf-gcc -mabi=ilp32 -march=rv32ic \
//       -nostdlib -nostartfiles -Os -I../../eda/cpu_riscv_veryl/src/sw \
//       -Wl,-T../../eda/cpu_riscv_veryl/src/sw/link.ld spi_test.c -o spi_test.elf
//   ${RISCV}/bin/riscv64-unknown-elf-objcopy -O binary spi_test.elf spi_test.bin
//   od -An -tx4 -w4 -v spi_test.bin | sed 's/^ *//' > spi_test.hex
#include <stdint.h>
#include "sdcard.h"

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

static volatile uint32_t *const REG_GPIO_OUT = (volatile uint32_t *)0xA0000000;

static __attribute__((noreturn)) void done(uint32_t code)
{
    *REG_GPIO_OUT = code;
    for (;;) {
    }
}

static uint8_t buf[512];

void __attribute__((noreturn)) main(void)
{
    // Divider 1 is plenty in simulation (SCLK = clk/4).
    int rc = sd_init(1, 1);
    if (rc != 0) {
        done(0xBAD00010u | (uint32_t)rc);
    }
    rc = sd_read_block(0, buf);
    if (rc != 0) {
        done(0xBAD00020u | (uint32_t)rc);
    }
    static const char sig[8] = {'S', 'D', 'O', 'K', 'S', 'D', 'O', 'K'};
    for (int i = 0; i < 8; i++) {
        if (buf[i] != (uint8_t)sig[i]) {
            done(0xBAD00030u | (uint32_t)i);
        }
    }
    // Also check a byte deeper into the block to confirm the full 512-byte
    // transfer landed (block 0 byte 16 = 0x10 in the generated image).
    if (buf[16] != 0x10) {
        done(0xBAD00040u);
    }
    done(0x600D0000u);
}
