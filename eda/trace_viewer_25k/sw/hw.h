// Trace viewer SoC (src/top_viewer.veryl) registers.
#ifndef VIEWER_HW_H
#define VIEWER_HW_H
#include <stdint.h>

#define REG32(a)       (*(volatile uint32_t *)(a))
#define GPIO_OUT       REG32(0xA0000000u)
#define GPIO_IN        REG32(0xA0000004u)
#define UART_BASE      0xA0001000u
#define UART_THR       (*(volatile uint8_t *)(UART_BASE + 0))
#define UART_LSR       (*(volatile uint8_t *)(UART_BASE + 5))
#define UART_RBR       (*(volatile uint8_t *)(UART_BASE + 0))
#define SYS_CYCLE      REG32(0xA0002000u)
#define SYS_FREQ       REG32(0xA0002004u)
#define CON_BASE       0xA0010000u            // TextConsoleHd, cell c at +2c (char, attr)
#define RVT_BASE       0xA0020000u            // RvtView
#define RVT_W(i)       REG32(RVT_BASE + 4u * (uint32_t)(i))
#define RVT_CTRL       REG32(RVT_BASE + 0x1800u)
#define RVT_HOT_BASE   REG32(RVT_BASE + 0x1804u)
#define RVT_HOT_CFG    REG32(RVT_BASE + 0x1808u)
#define RVT_LINK_ERRS  REG32(RVT_BASE + 0x180Cu)
#define USB_TX         REG32(0xA0003000u)     // UsbPipe: push a word (LSB byte first)
#define USB_ST         REG32(0xA0003004u)     //   [15:0] TX free words, [16] configured, [17] RX byte ready
#define USB_RX         REG32(0xA0003008u)     //   pop: [7:0] byte, [8] valid

#define COLS 160
#define ROWS 45

// rvt_stats word map
#define W_MAGIC    0
#define W_CYC      1
#define W_IVL      2
#define W_INST     3
#define W_TRAP     4
#define W_SYNC     5
#define W_ERR      6
#define W_LOST     7
#define W_TIME     8
#define W_OOR      9
#define W_TICNT    10
#define W_TCYC     11
#define W_TAT      12
#define W_HBASE    13
#define W_HCFG     14
#define W_FLAGS    15
#define W_MIX      16
#define W_TRAPS    80
#define W_HOT      144
#define W_RECENT   1168
#define W_TLOG     1424
#define NWORDS     1488                      // words in a dump ('V'); the marker follows
#define W_MARK     1488                      // latest marker tval (0x5A_id_00B), see linux/mark.S
#define W_MARKN    1489                      // markers seen since reset
#define W_STALL    1490                      // 8 words: cycles with no retire by reason (pipeline trace)
#define FLAG_PMODE (1u << 29)                // W_FLAGS: the 20K sends STALL packets (make TRACE_PIPE=1)
#define RX_HZ      92708333u                  // receive word clock (742.5 Mbps link: 50 MHz x 89/48, ~80 % valid)
#endif
