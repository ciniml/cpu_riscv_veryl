# Tiny payload for the SD-boot directed test (test_top_ddr3_sdboot).
# The DDR3 bootrom streams this from the SD model into DDR3 at
# 0x8000_0000 and jumps here with a0 = 0, a1 = DTB address. We verify the
# jump handoff and that DDR3 holds what the bootrom wrote:
#   - a1 must equal 0x8001_0000 (the fake DTB segment's load address)
#   - the word the bootrom wrote there must read back as 0xD00D_FEED
# then report success (0x600D_0000) / failure (0xBAD0_000x) on GPIO OUT.
#
# Regenerate the committed test SD image (test/data/sdboot_sd.hex):
#   RV=${RISCV}/bin/riscv64-unknown-elf-
#   $RV"gcc" -march=rv32i -mabi=ilp32 -nostdlib -nostartfiles \
#       -Wl,-Ttext=0x80000000 sdboot_payload.S -o sdboot_payload.elf
#   $RV"objcopy" -O binary sdboot_payload.elf sdboot_payload.bin
#   printf '\xed\xfe\x0d\xd0' > sdboot_dtb.bin           # 0xD00DFEED marker
#   python3 ../../tools/mksdimage.py -o sdboot.img \
#       --entry 0x80000000 --a1 0x80010000 \
#       --seg 0x80000000:sdboot_payload.bin \
#       --seg 0x80010000:sdboot_dtb.bin --hex sdboot_sd.hex
    .section .text.init, "ax"
    .globl _start
_start:
    li      t0, 0xA0000000          # GPIO OUT
    li      t2, 0x80010000          # expected a1 (fake DTB address)
    bne     a1, t2, fail1
    lw      t3, 0(a1)               # marker written by the bootrom into DDR3
    li      t4, 0xd00dfeed
    bne     t3, t4, fail2
    li      t1, 0x600D0000          # PASS
    sw      t1, 0(t0)
1:  j       1b
fail1:
    li      t1, 0xBAD00001
    sw      t1, 0(t0)
2:  j       2b
fail2:
    li      t1, 0xBAD00002
    sw      t1, 0(t0)
3:  j       3b
