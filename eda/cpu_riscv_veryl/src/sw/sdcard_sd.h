// Native-SD (4-bit) block reader driving the SdHostCtrl peripheral
// (src/sd_host_ctrl.veryl, doc/sd_host_ctrl.md). This is the SD *bus mode*
// counterpart of sdcard.h (which speaks SPI mode): it initialises the card
// with CMD2/CMD3/CMD7/ACMD6, switches to the 4-bit data bus, and reads
// 512-byte blocks over DAT0-3 — much faster than 1-bit SPI. Read-only,
// enough for the bootrom to stream a Linux image into DDR3.
#ifndef SDCARD_SD_H
#define SDCARD_SD_H

#include <stdint.h>

#ifndef SD4_BASE
#define SD4_BASE 0xA0008000u
#endif

#define SD4_ARG    (*(volatile uint32_t *)(SD4_BASE + 0x00))
#define SD4_CMD    (*(volatile uint32_t *)(SD4_BASE + 0x04))
#define SD4_STATUS (*(volatile uint32_t *)(SD4_BASE + 0x08))
#define SD4_RESP0  (*(volatile uint32_t *)(SD4_BASE + 0x0C))
#define SD4_CTRL   (*(volatile uint32_t *)(SD4_BASE + 0x1C))
#define SD4_DATA   (*(volatile uint32_t *)(SD4_BASE + 0x20))

// CMD[7:6] response type
#define SD4_R_NONE 0u
#define SD4_R_48   1u   // R1 / R1b / R3 / R6 / R7
#define SD4_R_136  2u   // R2

// STATUS bits
#define SD4_ST_BUSY      (1u << 0)
#define SD4_ST_DATA_DONE (1u << 2)
#define SD4_ST_RESP_TO   (1u << 4)

static int sd4_hc = 1; // block-addressed (SDHC) vs byte-addressed (SDSC)

// Issue a command; block until it completes; return RESP0 (the 32-bit
// response payload: card status / OCR / R6 arg).
static uint32_t sd4_command(uint32_t idx, uint32_t resp, uint32_t data, uint32_t arg)
{
    SD4_ARG = arg;
    SD4_CMD = (data << 8) | (resp << 6) | (idx & 0x3fu);
    while (SD4_STATUS & SD4_ST_BUSY) {
    }
    return SD4_RESP0;
}

static inline void sd4_setclk(uint8_t clkdiv, int wide)
{
    SD4_CTRL = ((wide ? 1u : 0u) << 8) | clkdiv;
}

// Initialise the card into 4-bit SD mode. clkdiv_slow for init, clkdiv_fast
// for the bulk transfer. Returns 0 on success, else a failing-step code.
static int sd4_init(uint8_t clkdiv_slow, uint8_t clkdiv_fast)
{
    sd4_setclk(clkdiv_slow, 0);          // slow, 1-bit for init

    sd4_command(0, SD4_R_NONE, 0, 0);    // CMD0 GO_IDLE (no response)
    sd4_command(8, SD4_R_48, 0, 0x1aau); // CMD8 SEND_IF_COND (R7)

    // ACMD41 with HCS until the card leaves busy (OCR bit31 = 1).
    uint32_t ocr = 0;
    int ok = 0;
    for (int i = 0; i < 20000; i++) {
        sd4_command(55, SD4_R_48, 0, 0);            // APP_CMD (RCA 0 pre-select)
        ocr = sd4_command(41, SD4_R_48, 0, 0x40ff8000u); // ACMD41 (R3 = OCR)
        if (ocr & 0x80000000u) {
            ok = 1;
            break;
        }
    }
    if (!ok) {
        return 1;
    }
    sd4_hc = (ocr & 0x40000000u) ? 1 : 0;           // CCS

    sd4_command(2, SD4_R_136, 0, 0);                // CMD2 ALL_SEND_CID (R2)
    uint32_t r6 = sd4_command(3, SD4_R_48, 0, 0);   // CMD3 SEND_RELATIVE_ADDR (R6)
    uint32_t rca = r6 >> 16;                         // RCA in the high 16 bits
    uint32_t rca_arg = rca << 16;

    sd4_command(7, SD4_R_48, 0, rca_arg);           // CMD7 SELECT_CARD (R1b)
    sd4_command(55, SD4_R_48, 0, rca_arg);          // APP_CMD (selected)
    sd4_command(6, SD4_R_48, 0, 2);                 // ACMD6 SET_BUS_WIDTH = 4-bit
    if (!sd4_hc) {
        sd4_command(16, SD4_R_48, 0, 512);          // SDSC: fix block length
    }

    sd4_setclk(clkdiv_fast, 1);                     // fast, 4-bit for reads
    return 0;
}

// Read one 512-byte block into buf. Returns 0 on success.
static int sd4_read_block(uint32_t block, uint8_t *buf)
{
    uint32_t arg = sd4_hc ? block : (block << 9);
    sd4_command(17, SD4_R_48, 1, arg);              // CMD17 + 512-byte data
    if (!(SD4_STATUS & SD4_ST_DATA_DONE)) {
        return 1;
    }
    // The block buffer packs bytes MSB-nibble first, so each 32-bit word is
    // {b0,b1,b2,b3} big-endian; store the bytes back in card order.
    for (int k = 0; k < 128; k++) {
        uint32_t w = SD4_DATA;
        buf[4 * k + 0] = (uint8_t)(w >> 24);
        buf[4 * k + 1] = (uint8_t)(w >> 16);
        buf[4 * k + 2] = (uint8_t)(w >> 8);
        buf[4 * k + 3] = (uint8_t)(w);
    }
    return 0;
}

#endif // SDCARD_SD_H
