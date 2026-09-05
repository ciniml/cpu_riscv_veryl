// Minimal SD/MMC-over-SPI block reader for the riscv-veryl bootrom.
// Talks to the memory-mapped SpiMaster (src/spi_master.veryl) and speaks
// just enough of the SD SPI protocol to initialise an SDHC card and read
// 512-byte blocks — used to stream a Linux image from a microSD into
// DDR3. Single-file, no dependencies beyond the SPI registers.
//
// SPI register block base is SD_SPI_BASE (default 0xA000_3000):
//   +0x0 DATA  (R/W)  write starts an 8-bit transfer; read returns the
//                     received byte once BUSY clears.
//   +0x4 CTRL  (R/W)  bit0 CS_N, [15:8] CLKDIV.
//   +0x8 STATUS (R)   bit0 BUSY.
#ifndef SDCARD_H
#define SDCARD_H

#include <stdint.h>

#ifndef SD_SPI_BASE
#define SD_SPI_BASE 0xA0003000u
#endif

#define SD_REG_DATA   (*(volatile uint32_t *)(SD_SPI_BASE + 0x0))
#define SD_REG_CTRL   (*(volatile uint32_t *)(SD_SPI_BASE + 0x4))
#define SD_REG_STATUS (*(volatile uint32_t *)(SD_SPI_BASE + 0x8))

// Full-duplex transfer of one byte; returns the byte clocked in.
static inline uint8_t sd_spi_xfer(uint8_t b)
{
    SD_REG_DATA = b;
    while (SD_REG_STATUS & 1u) {
    }
    return (uint8_t)(SD_REG_DATA & 0xffu);
}

// Current SPI clock divider (set by sd_init, reused by later CS toggles).
static uint8_t sd_clkdiv_cur = 255;

// Card addressing: 1 = block-addressed (SDHC/SDXC, CMD17 arg = block),
// 0 = byte-addressed (standard capacity, CMD17 arg = block << 9). Learned
// from the OCR CCS bit in sd_init.
static int sd_block_addressed = 1;
// The 4 OCR bytes from CMD58 (MSB first), for diagnostics.
static uint8_t sd_ocr[4] = {0, 0, 0, 0};

// CS_N and clock divider are the low bits of CTRL. cs=1 deasserts.
static inline void sd_cs(int cs, uint8_t clkdiv)
{
    sd_clkdiv_cur = clkdiv;
    SD_REG_CTRL   = ((uint32_t)clkdiv << 8) | (cs ? 1u : 0u);
}

// Send a command (idx | 0x40, 32-bit arg, crc) and return the R1 byte.
static uint8_t sd_command(uint8_t idx, uint32_t arg, uint8_t crc)
{
    sd_spi_xfer(0xff);                        // flush / Ncc
    sd_spi_xfer(0x40 | idx);
    sd_spi_xfer((uint8_t)(arg >> 24));
    sd_spi_xfer((uint8_t)(arg >> 16));
    sd_spi_xfer((uint8_t)(arg >> 8));
    sd_spi_xfer((uint8_t)arg);
    sd_spi_xfer(crc);
    // R1: first response byte with bit7 == 0, within a few Ncr bytes.
    for (int i = 0; i < 16; i++) {
        uint8_t r = sd_spi_xfer(0xff);
        if ((r & 0x80u) == 0) {
            return r;
        }
    }
    return 0xff;
}

// Initialise the card into SPI mode. Returns 0 on success.
// clkdiv_slow is used during init (<=400 kHz), clkdiv_fast afterwards.
static int sd_init(uint8_t clkdiv_slow, uint8_t clkdiv_fast)
{
    // 74+ clocks with CS high to enter native SPI mode.
    sd_cs(1, clkdiv_slow);
    for (int i = 0; i < 10; i++) {
        sd_spi_xfer(0xff);
    }
    sd_cs(0, clkdiv_slow);

    // CMD0: go idle (R1 = 0x01).
    int ok = 0;
    for (int i = 0; i < 100; i++) {
        if (sd_command(0, 0, 0x95) == 0x01) {
            ok = 1;
            break;
        }
    }
    if (!ok) {
        sd_cs(1, clkdiv_slow);
        return 1;
    }

    // CMD8: voltage check (SDv2). Read the 4 trailing R7 bytes.
    (void)sd_command(8, 0x000001aa, 0x87);
    for (int i = 0; i < 4; i++) {
        sd_spi_xfer(0xff);
    }

    // ACMD41 with HCS set, until the card leaves idle (R1 = 0x00).
    ok = 0;
    for (int i = 0; i < 20000; i++) {
        (void)sd_command(55, 0, 0x65);
        if (sd_command(41, 0x40000000, 0x77) == 0x00) {
            ok = 1;
            break;
        }
    }
    if (!ok) {
        sd_cs(1, clkdiv_slow);
        return 2;
    }

    // CMD58: read OCR. Bit 30 (CCS) distinguishes block-addressed
    // (SDHC/SDXC) from byte-addressed (standard capacity) cards. The OCR
    // follows the R1 byte, MSB first, so byte 0 holds bits 31..24 and
    // CCS = byte0 & 0x40.
    (void)sd_command(58, 0, 0xff);
    for (int i = 0; i < 4; i++) {
        sd_ocr[i] = sd_spi_xfer(0xff);
    }
    sd_block_addressed = (sd_ocr[0] & 0x40u) ? 1 : 0;

    // Standard-capacity cards use byte addressing and a settable block
    // length; fix it at 512 (SDHC ignores CMD16).
    if (!sd_block_addressed) {
        (void)sd_command(16, 512, 0xff);
    }

    sd_cs(1, clkdiv_fast);                    // deassert, remember fast divider
    return 0;
}

// Last CMD17 R1 byte, for diagnostics.
static uint8_t sd_last_r1 = 0xff;

// Read one 512-byte block (SDHC block addressing) into buf, once.
// Returns 0 ok, 1 = CMD17 error, 2 = no data token.
static int sd_read_block_once(uint32_t block, uint8_t *buf)
{
    sd_cs(0, sd_clkdiv_cur);                  // assert CS at the fast divider
    uint32_t arg = sd_block_addressed ? block : (block << 9);
    uint8_t r1 = sd_command(17, arg, 0xff);
    sd_last_r1 = r1;
    if (r1 != 0x00) {
        sd_cs(1, sd_clkdiv_cur);
        return 1;
    }
    // Wait for the data token 0xFE.
    int got = 0;
    for (int i = 0; i < 100000; i++) {
        if (sd_spi_xfer(0xff) == 0xfe) {
            got = 1;
            break;
        }
    }
    if (!got) {
        sd_cs(1, sd_clkdiv_cur);
        return 2;
    }
    for (int i = 0; i < 512; i++) {
        buf[i] = sd_spi_xfer(0xff);
    }
    sd_spi_xfer(0xff); // CRC hi
    sd_spi_xfer(0xff); // CRC lo
    sd_cs(1, sd_clkdiv_cur);
    return 0;
}

// Number of read attempts per block (retries recover a marginal SPI read
// on real wiring, e.g. a microSD on dock header pins at a few MHz).
#ifndef SD_READ_RETRIES
#define SD_READ_RETRIES 5
#endif

// Read one 512-byte block into buf, retrying on failure. Between attempts
// the card is given 8 idle clocks with CS deasserted to resync. Returns 0
// on success, else the last attempt's failure code (1 or 2).
static int sd_read_block(uint32_t block, uint8_t *buf)
{
    int rc = 1;
    for (int attempt = 0; attempt < SD_READ_RETRIES; attempt++) {
        rc = sd_read_block_once(block, buf);
        if (rc == 0) {
            return 0;
        }
        sd_cs(1, sd_clkdiv_cur);              // ensure deasserted
        sd_spi_xfer(0xff);                    // 8 idle clocks to resync
    }
    return rc;
}

// Boot-image loader: read a superblock at `hdr_block` describing a payload
// on the card and stream it into memory, returning the entry address (or
// 0 on failure). Superblock layout (little-endian, block hdr_block):
//   [0..3]   magic 'R','V','3','2'
//   [4..7]   load byte-address
//   [8..11]  payload length in bytes
//   [12..15] entry byte-address
// The payload occupies the blocks immediately after hdr_block.
static uint32_t sd_load_image(uint32_t hdr_block)
{
    uint8_t hdr[512];
    if (sd_read_block(hdr_block, hdr) != 0) {
        return 0;
    }
    if (hdr[0] != 'R' || hdr[1] != 'V' || hdr[2] != '3' || hdr[3] != '2') {
        return 0;
    }
    uint32_t load = (uint32_t)hdr[4] | ((uint32_t)hdr[5] << 8) | ((uint32_t)hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
    uint32_t len  = (uint32_t)hdr[8] | ((uint32_t)hdr[9] << 8) | ((uint32_t)hdr[10] << 16) | ((uint32_t)hdr[11] << 24);
    uint32_t entry = (uint32_t)hdr[12] | ((uint32_t)hdr[13] << 8) | ((uint32_t)hdr[14] << 16) | ((uint32_t)hdr[15] << 24);
    uint32_t nblocks = (len + 511u) / 512u;
    uint8_t *dst = (uint8_t *)load;
    for (uint32_t b = 0; b < nblocks; b++) {
        if (sd_read_block(hdr_block + 1u + b, dst + b * 512u) != 0) {
            return 0;
        }
    }
    return entry;
}

// -------------------------------------------------------------------------
// Multi-segment boot image (used by the DDR3 bootrom to stream OpenSBI +
// kernel + DTB into DDR3 and then jump). The superblock (one 512-byte
// block at `hdr_block`, little-endian) describes several segments that may
// each land at a different address:
//
//   [0..3]   magic 'R','V','S','D'
//   [4..5]   version (u16, == 1)
//   [6..7]   nseg    (u16, 1..SD_BOOT_MAX_SEG)
//   [8..11]  entry   — jump target PC (e.g. 0x8000_0000)
//   [12..15] arg1    — value loaded into a1 at jump (e.g. DTB address)
//   [16..]   nseg × 16-byte segment descriptors:
//              +0  load byte-address
//              +4  length in bytes
//              +8  start_block (absolute SD block index of this segment)
//              +12 flags (reserved, 0)
//
// The host builds the image with tools/mksdimage.py. Returns 0 on success
// and fills *entry / *arg1; non-zero is a failing step code.
#define SD_BOOT_MAGIC0 'R'
#define SD_BOOT_MAGIC1 'V'
#define SD_BOOT_MAGIC2 'S'
#define SD_BOOT_MAGIC3 'D'
#define SD_BOOT_MAX_SEG 16u

static inline uint32_t sd_rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Optional per-segment progress callback (block index within segment,
// total blocks). Pass 0 for none.
typedef void (*sd_boot_progress_fn)(uint32_t seg, uint32_t done_blocks, uint32_t total_blocks);

static int sd_boot_load(uint32_t hdr_block, uint32_t *entry, uint32_t *arg1, sd_boot_progress_fn prog)
{
    uint8_t hdr[512];
    if (sd_read_block(hdr_block, hdr) != 0) {
        return 1;
    }
    if (hdr[0] != SD_BOOT_MAGIC0 || hdr[1] != SD_BOOT_MAGIC1 || hdr[2] != SD_BOOT_MAGIC2 || hdr[3] != SD_BOOT_MAGIC3) {
        return 2;
    }
    uint32_t version = (uint32_t)hdr[4] | ((uint32_t)hdr[5] << 8);
    uint32_t nseg    = (uint32_t)hdr[6] | ((uint32_t)hdr[7] << 8);
    if (version != 1u || nseg == 0u || nseg > SD_BOOT_MAX_SEG) {
        return 3;
    }
    if (entry != 0) {
        *entry = sd_rd_u32(&hdr[8]);
    }
    if (arg1 != 0) {
        *arg1 = sd_rd_u32(&hdr[12]);
    }
    for (uint32_t s = 0; s < nseg; s++) {
        const uint8_t *d = &hdr[16 + s * 16];
        uint32_t load  = sd_rd_u32(&d[0]);
        uint32_t len   = sd_rd_u32(&d[4]);
        uint32_t start = sd_rd_u32(&d[8]);
        uint32_t nblk  = (len + 511u) / 512u;
        uint8_t *dst = (uint8_t *)load;
        for (uint32_t b = 0; b < nblk; b++) {
            if (sd_read_block(start + b, dst + b * 512u) != 0) {
                return 4;
            }
            if (prog != 0 && (b & 0x3ffu) == 0u) {
                prog(s, b, nblk);
            }
        }
        if (prog != 0) {
            prog(s, nblk, nblk);
        }
    }
    return 0;
}

#endif // SDCARD_H
