// Directed integration test for SdHostCtrl driven through the full TopDdr3
// (CPU -> DMemDecoder -> SdHostCtrl -> sd_4bit_model). Runs from the
// bootrom BSRAM: initialise the card in 4-bit SD mode, read block 1, and
// check the pattern the model serves (block 1 byte i = i & 0xff). Result on
// GPIO OUT: 0x600D0000 pass, 0xBAD0_00xx fail.
//
// Build (see test/data — mirrors spi_test.c):
//   ${RISCV}/bin/riscv64-unknown-elf-gcc -mabi=ilp32 -march=rv32ic \
//     -nostdlib -nostartfiles -Os -I../../eda/cpu_riscv_veryl/src/sw \
//     -Wl,-T../../eda/cpu_riscv_veryl/src/sw/link.ld sd4_boot_test.c -o sd4_boot_test.elf
//   objcopy -O binary sd4_boot_test.elf sd4_boot_test.bin
//   od -An -tx4 -w4 -v sd4_boot_test.bin | sed 's/^ *//' > sd4_boot_test.hex
#include <stdint.h>
#include "sdcard_sd.h"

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
    int rc = sd4_init(1, 1); // fast dividers are fine in simulation
    if (rc != 0) {
        done(0xBAD00010u | (uint32_t)rc);
    }
    rc = sd4_read_block(1, buf);
    if (rc != 0) {
        done(0xBAD00020u | (uint32_t)rc);
    }
    for (int i = 0; i < 512; i++) {
        if (buf[i] != (uint8_t)(i & 0xff)) {
            done(0xBAD00030u | (uint32_t)(i & 0xf));
        }
    }
    done(0x600D0000u);
}
