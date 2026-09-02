// 16550-compatible UART at 0xA000_1000 (see src/uart.veryl).
// Byte-addressed registers; the line format is fixed 8N1 and the baud
// rate is set by the FPGA build (DLL/DLM only round-trip).
#ifndef UART16550_H
#define UART16550_H

#include <stdint.h>

#define UART16550_BASE 0xA0001000u

#define UART16550_RBR (*(volatile uint8_t *)(UART16550_BASE + 0u)) // read
#define UART16550_THR (*(volatile uint8_t *)(UART16550_BASE + 0u)) // write
#define UART16550_IER (*(volatile uint8_t *)(UART16550_BASE + 1u))
#define UART16550_IIR (*(volatile uint8_t *)(UART16550_BASE + 2u)) // read
#define UART16550_FCR (*(volatile uint8_t *)(UART16550_BASE + 2u)) // write
#define UART16550_LCR (*(volatile uint8_t *)(UART16550_BASE + 3u))
#define UART16550_MCR (*(volatile uint8_t *)(UART16550_BASE + 4u))
#define UART16550_LSR (*(volatile uint8_t *)(UART16550_BASE + 5u))
#define UART16550_SCR (*(volatile uint8_t *)(UART16550_BASE + 7u))

#define UART16550_IER_ERBFI 0x01u // RX data available interrupt
#define UART16550_IER_ETBEI 0x02u // THR empty interrupt
#define UART16550_LSR_DR    0x01u // RX FIFO has data
#define UART16550_LSR_THRE  0x20u // TX FIFO empty (up to 16 bytes may be written)
#define UART16550_LSR_TEMT  0x40u // TX FIFO empty and shifter idle

// Blocking transmit of one byte.
static inline void uart16550_putc(char c)
{
    while ((UART16550_LSR & UART16550_LSR_THRE) == 0u) { }
    UART16550_THR = (uint8_t)c;
}

// Non-blocking receive: the byte (0..255) or -1 if the RX FIFO is empty.
static inline int uart16550_getc_nb(void)
{
    if ((UART16550_LSR & UART16550_LSR_DR) == 0u) {
        return -1;
    }
    return (int)UART16550_RBR;
}

#endif
