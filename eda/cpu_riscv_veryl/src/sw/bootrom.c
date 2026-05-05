// Minimal blink demo for the riscv-veryl FPGA build.
// Writes a rotating bit pattern to the GPIO output (mapped at 0xA0000000).
//
// The reset vector lives at 0x00000000 and just jumps to `start`. We don't
// implement traps yet, so the other entries also jump to `start`.

#include <stdint.h>

extern void __attribute__((naked))
__attribute__((section(".isr_vector"))) isr_vector(void)
{
    asm volatile ("j start");  // 0x00 reset
    asm volatile ("j start");  // 0x04 unused
    asm volatile ("j start");  // 0x08 unused
    asm volatile ("j start");  // 0x0c unused
    asm volatile ("j start");  // 0x10 unused
    asm volatile ("j start");  // 0x14 unused
    asm volatile ("j start");  // 0x18 unused
    asm volatile ("j start");  // 0x1c unused
}

void __attribute__((noreturn)) main(void);
extern uint32_t _bss_start;
extern uint32_t _bss_end;

static void init(void)
{
    uint32_t *bss_end = &_bss_end;
    for (volatile uint32_t *bss = &_bss_start; bss < bss_end; bss++) {
        *bss = 0;
    }
}

extern void __attribute__((naked)) start(void)
{
    asm volatile ("la sp, ramend");
    asm volatile ("addi sp, sp, -4");
    init();
    main();
}

static volatile uint32_t * const REG_GPIO_OUT = (volatile uint32_t *)0xA0000000;

void __attribute__((noreturn)) main(void)
{
    const uint32_t LED_BITS = 6;
    uint32_t counter = 0;
    uint32_t led_out = 1;

    for (;;) {
        if ((counter & 0xffffu) == 0xffffu) {
            led_out = (led_out << 1) | (led_out >> (LED_BITS - 1));
            led_out &= (1u << LED_BITS) - 1u;
        }
        *REG_GPIO_OUT = led_out;
        counter++;
    }
}
