# SD カードローダ (SPI)

DDR3 上に十数 MB の Linux イメージ (OpenSBI + カーネル + initramfs) を
載せるための microSD ローダ。UART ローダ (4 KiB 上限) の代替。

## 構成

| ファイル | 内容 |
|---|---|
| `src/spi_master.veryl` | `SpiMaster` — メモリマップ SPI マスタ (mode 0, MSB first, 8 bit 転送)。DATA/CTRL/STATUS の 3 レジスタ |
| `sim/sd/sd_spi_model.sv` | Verilator 用 SD カード (SPI モード) 振る舞いモデル。CMD0/8/58/55/ACMD41/16/17/18/12、SDHC ブロックアドレッシング |
| `eda/cpu_riscv_veryl/src/sw/sdcard.h` | `sd_init` / `sd_read_block` / `sd_load_image` (ブートイメージ用スーパブロックローダ)。bootrom から再利用 |
| `test/data/spi_test.c` | 指向テスト (`test_spi`): SD 初期化 → ブロック 0 読出 → 署名検証。結果は GPIO OUT (0x600D0000 / 0xBAD0_00xx) |

## アドレスマップ (SPI、既定 0xA000_3000、DMemDecoder の `spi` スロット)

| Offset | 名前 | R/W | 内容 |
|---|---|---|---|
| +0x0 | DATA | R/W | 書込で 8 bit 全二重転送を開始、読出で受信バイト |
| +0x4 | CTRL | R/W | bit0 CS_N、[15:8] CLKDIV (SCLK 周期 = 2*(CLKDIV+1) CPU クロック) |
| +0x8 | STATUS | R | bit0 BUSY |

SPI mode 0: SCLK アイドル L、MOSI は立下りで更新、MISO は立上りでサンプル、
MSB first。`o_spi_sclk` / `o_mosi` / `o_cs_n` / `i_miso` を Top / TopDdr3 が
公開。Tang Nano 9K ラッパーは未使用 (tie-off)。Tang Primer 20K ラッパーは
実機の microSD ピン割当が未確定のため現状 tie-off (実機着手時にピン追加)。

## スーパブロック形式 (`sd_load_image`)

先頭ブロック (既定 0) にリトルエンディアンで:

```
[0..3]   magic 'R','V','3','2'
[4..7]   ロード先バイトアドレス (例: 0x8000_0000)
[8..11]  ペイロード長 (バイト)
[12..15] エントリアドレス
```

ペイロードは次のブロックから連続配置。`sd_load_image` は該当ブロック数を
ロード先へ順に読み込み、エントリアドレスを返す (失敗時 0)。

## 検証

- `make test VERYL_TEST_ARGS="-t test_spi"` — SpiMaster + SD モデルの
  初期化とブロック読出 (指向テスト、パス)。

## 残件 (実機隣接)

- bootrom への SD ブート経路の組込み (`sd_load_image` → DDR3 → ジャンプ)。
  共有 bootrom を壊さないよう `#ifdef BOOTROM_SD` で opt-in にする想定。
- Tang Primer 20K Dock の microSD ピン割当 (回路図確認)。
- フルイメージ (OpenSBI + Linux) を載せた SD イメージからの起動を
  Verilator (TopDdr3 + DDR3 モデル + SD モデル) で通す検証。
