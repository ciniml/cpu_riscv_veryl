# SD カードローダ (SPI)

DDR3 上に十数 MB の Linux イメージ (OpenSBI + カーネル + initramfs) を
載せるための microSD ローダ。UART ローダ (4 KiB 上限) の代替。

## 構成

| ファイル | 内容 |
|---|---|
| `src/spi_master.veryl` | `SpiMaster` — メモリマップ SPI マスタ (mode 0, MSB first, 8 bit 転送)。DATA/CTRL/STATUS の 3 レジスタ |
| `sim/sd/sd_spi_model.sv` | Verilator 用 SD カード (SPI モード) 振る舞いモデル。CMD0/8/58/55/ACMD41/16/17/18/12、SDHC ブロックアドレッシング |
| `eda/cpu_riscv_veryl/src/sw/sdcard.h` | `sd_init` / `sd_read_block` / `sd_load_image` (単一セグメント) / `sd_boot_load` (マルチセグメント、下記)。bootrom から再利用 |
| `eda/cpu_riscv_ddr3/src/sw/bootrom_ddr3.c` | Primer 20K 用 SD ブート bootrom。DDR3 初期化待ち → SD からマルチセグメントイメージを DDR3 へ → `a0=0, a1=dtb` でジャンプ。失敗時は UART ローダにフォールバック |
| `tools/mksdimage.py` | ホスト側 SD イメージ生成 (スーパブロック + セグメント連結、`.img` と SD モデル用 `.hex`) |
| `test/data/spi_test.c` | 指向テスト (`test_spi`): SD 初期化 → ブロック 0 読出 → 署名検証。結果は GPIO OUT (0x600D0000 / 0xBAD0_00xx) |
| `test/data/sdboot_payload.S` | `test_top_ddr3_sdboot` のペイロード。DDR3 上で `a1` と DDR3 マーカーを検証して GPIO に結果 |

## アドレスマップ (SPI、既定 0xA000_3000、DMemDecoder の `spi` スロット)

| Offset | 名前 | R/W | 内容 |
|---|---|---|---|
| +0x0 | DATA | R/W | 書込で 8 bit 全二重転送を開始、読出で受信バイト |
| +0x4 | CTRL | R/W | bit0 CS_N、[15:8] CLKDIV (SCLK 周期 = 2*(CLKDIV+1) CPU クロック) |
| +0x8 | STATUS | R | bit0 BUSY |

SPI mode 0: SCLK アイドル L、MOSI は立下りで更新、MISO は立上りでサンプル、
MSB first。`o_spi_sclk` / `o_mosi` / `o_cs_n` / `i_miso` を Top / TopDdr3 が
公開。Tang Nano 9K ラッパーは未使用 (tie-off)。Tang Primer 20K ラッパーは
SOM の microSD (SDIO_CLK N10 / CMD R14 = MOSI / D0 M8 = MISO / D3 N11 = CS#) を
`SpiMaster` に結線済み (9dd187a)。

## 単一セグメント形式 (`sd_load_image`)

小さなペイロードを 1 箇所に載せる簡易形式。先頭ブロックにリトルエンディアンで:

```
[0..3]   magic 'R','V','3','2'
[4..7]   ロード先バイトアドレス
[8..11]  ペイロード長 (バイト)
[12..15] エントリアドレス
```

ペイロードは次のブロックから連続配置。エントリアドレスを返す (失敗時 0)。

## マルチセグメント形式 (`sd_boot_load`、SD ブート bootrom が使用)

OpenSBI `fw_payload` と DTB を別アドレスに載せるための形式。先頭ブロック
(既定 0) のスーパブロックにリトルエンディアンで:

```
[0..3]   magic 'R','V','S','D'
[4..5]   version (u16, = 1)
[6..7]   nseg    (u16, 1..16)
[8..11]  entry   — ジャンプ先 PC (例: 0x8000_0000)
[12..15] arg1    — ジャンプ時に a1 に載る値 (例: DTB アドレス)
[16..]   nseg × 16 byte のセグメント記述子:
           +0  ロード先バイトアドレス
           +4  長さ (バイト)
           +8  開始ブロック (SD の絶対ブロック番号)
           +12 flags (予約, 0)
```

`sd_boot_load(hdr_block, &entry, &arg1, progress)` は各セグメントを
指定ブロックからロード先へ流し込み、`entry`/`arg1` を返す (0 成功、
非 0 は失敗ステップ)。イメージは `tools/mksdimage.py` で生成する:

```sh
tools/mksdimage.py -o sd.img \
    --entry 0x80000000 --a1 0x83f80000 \
    --seg 0x80000000:fw_payload.bin \
    --seg 0x83f80000:riscv-veryl.dtb
# 実機カードへ:  sudo dd if=sd.img of=/dev/sdX bs=1M conv=fsync
# SD モデル用 hex も欲しいときは --hex sd.hex を追加
```

## SD ブート bootrom (`bootrom_ddr3.c`)

Primer 20K の BSRAM 8 KiB に載る bootrom (START_ADDR=0x0000)。起動時に:

1. `Ddr3Ctrl` の init_done を待ち、オートキャリブレーション結果
   (STATUS.cal_ok/cal_fail、RD_CAL) を UART に出力。
2. SD を SPI モードで初期化 (`sd_init(255, 1)`: init は低速、転送は高速)。
3. ブロック 0 のスーパブロックから `sd_boot_load` でイメージを DDR3 へ。
4. `a0=0`(hartid)、`a1=arg1`(DTB) を設定して `entry` (0x8000_0000) へジャンプ。

どこかで失敗すると **UART ローダにフォールバック** する (Nano 9K と同じ
`"LOAD"`+`<le32 len>`+`<bytes>` で 4 KiB プログラムを 0x0000 に載せる)。
これにより SD カード無しでも `make user_ddr3-load` 等が使える。
`eda/cpu_riscv_ddr3/src/tangprimer20k/top.sv` は `bootrom_ddr3_*.hex` を
BSRAM に初期化する。

## 検証

- `make test VERYL_TEST_ARGS="-t test_spi"` — SpiMaster + SD モデルの
  初期化とブロック読出 (指向テスト、パス)。
- `make test VERYL_TEST_ARGS="-t test_top_ddr3_sdboot"` — **実ブート経路の
  エンドツーエンド**: TopDdr3 が実際の `bootrom_ddr3` を BSRAM から起動し、
  DDR3 初期化 → SD (SD モデル) からマルチセグメントイメージ
  (`sdboot_sd.hex`) を DDR3 に流し込み → ジャンプ → DDR3 上のペイロードが
  `a1` と DDR3 マーカー語を検証。約 41 万サイクルで PASS (2026-09-06)。

## 実機動作 (2026-09-06)

Tang Primer 20K で **microSD → 自作 DDR3 → OpenSBI → Sv32 Linux 起動を確認**。
`sim/linux` の `make sdimage BR_OUT=...` で焼いた 30 MB イメージ (fw_payload
0x8000_0000 + DTB 0x83F8_0000) を bootrom がロード → ジャンプで Linux が
シェルまで到達。実機で踏んだ点:

- **SDSC (2 GB) は byte-addressed**: CMD17 に block 番号をそのまま渡すと
  block 1 以降が非整列バイトアドレスになり R1=0x20 (address error)。CMD58 の
  OCR CCS ビットで判定し、byte-addressed カードは `block << 9` + CMD16 で
  ブロック長 512 に (`sd_block_addressed`)。SDHC/SDXC は従来どおり。
- **転送クロック**: bootrom は init を ~52 kHz、バルク転送を div=1 (~6.75 MHz)。
  30 MB のロードは 1 分弱かかる (programmed I/O、1 ビット SPI)。より速くする
  には div=0 (~13.5 MHz) か、イメージ (initramfs) の縮小。

## 残件 (任意)

- ロード高速化 (SPI クロック上げ / マルチブロック CMD18 / イメージ縮小)。
