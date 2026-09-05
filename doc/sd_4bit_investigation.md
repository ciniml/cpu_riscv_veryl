# SD 4-bit モード化の検討 (SD ブート高速化)

現状の SD ブートは **1-bit SPI モード**で 30 MB のイメージをロードするのに
~45 秒 (6.75 MHz) かかる。ネイティブ SD の **4-bit モード**に移行すると
理論上 ~15 倍速くなる。本書はその可否・工数・速度・代替案をまとめる。

## 1. 物理的前提: 配線は OK

Tang Primer 20K **SOM** 回路図 (`Tang_Primer_20K_SOM_3691_Schematic.pdf`)
より、microSD の全 SDIO 線が GW2A-18 のピンに出ている:

| 信号 | GW2A ピン | IOLOGIC | 現状の使途 (SPI) |
|---|---|---|---|
| SDIO_CLK | N10 | IOR27A | SCLK |
| SDIO_CMD | R14 | IOR7B  | MOSI |
| SDIO_D0  | M8  | IOR36A | MISO |
| **SDIO_D1** | **M7** | IOR47A | **未使用** |
| **SDIO_D2** | **M10** | IOR22A | **未使用** |
| SDIO_D3  | N11 | IOR22B | CS# |
| SDIO_DET | D15 | IOR5B  | 未使用 (カード検出) |

現状の SPI 実装は CLK/CMD/D0/D3 の 4 線しか使っていない。**4-bit 化には
M7 (D1) と M10 (D2) を pins.cst に追加するだけ**で、追加の配線・改造は不要。
すべて IOR (右 I/O バンク)・LVCMOS33 で同一電圧ドメイン。

## 2. プロトコルの違い (SPI モード → SD ネイティブモード)

4-bit は SPI の拡張ではなく **別プロトコル**。ここが工数の主因。

| | SPI モード (現状) | SD ネイティブ 4-bit |
|---|---|---|
| 選択 | CS# (D3) | CMD7 + RCA (CS 無し) |
| コマンド | CMD 線 (= MOSI)、CRC 任意 | CMD 線、**CRC7 必須**、48-bit、双方向 (open-drain→push-pull) |
| 応答 | R1/R7 バイト列 | R1/R2(136bit)/R3/R6/R7、CMD 線から受信 |
| データ | D0 (=MISO) 1 線、バイト単位 | **D0-D3 の 4 線**、ニブル単位、**各線 CRC16**、start/end ビット |
| 初期化 | CMD0/8/55/41/58/16 | CMD0/8/(55+41)/**CMD2(CID)**/**CMD3(RCA)**/CMD9(CSD)/**CMD7(選択)**/**ACMD6(4-bit 幅)**/CMD6(高速) |
| クロック | init 低速 → ~13.5 MHz 上限 (clk/2) | init 400 kHz → **25 MHz (DS)** / 50 MHz (HS) |

512 バイトのブロックは 4-bit で 1024 クロック (ニブル × 1024) + start/end +
CRC16 (16 クロック ×?)。CMD/DAT は双方向なので **IOBUF (tri-state) 制御**が要る。

## 3. RTL 工数: 新規 SD ホストコントローラ

`SpiMaster` (mode-0、8-bit、programmed I/O) では届かない。新モジュール
`SdHostCtrl` が要る (概算):

1. **クロック生成**: DDR3 用 rPLL (297 MHz) から分周。297/12 = 24.75 MHz
   (DS)、297/6 = 49.5 MHz (HS)。init は更に分周して ~400 kHz。CDC 注意。
2. **コマンドエンジン**: 48-bit シフト + CRC7 生成、応答受信 (R2 は 136-bit)。
   CMD 線の IOBUF 方向制御。
3. **データエンジン**: 4-bit 受信 FIFO、各線 CRC16 検証、ブロック framing
   (start bit → 512B nibble-serial → end bit → CRC16×4)。書込方向も同様。
4. **カード検出/初期化 FSM** と **バス幅切替 (ACMD6)**・高速切替 (CMD6)。
5. **バス接続**: 1 ブロック分をバッファして CPU に見せる (programmed I/O) か、
   `LineBusIf` マスタとして **DDR3 へ直接 DMA** (推奨、下記)。
6. **ソフト書換**: bootrom の `sdcard.h` を SD ネイティブ init/read に置換。

工数感: DDR3 コントローラほどタイミングはシビアでないが、プロトコルの
状態機械 (init/コマンド/データ/CRC/双方向 IO) は同程度の分量。**数日規模**。
Verilator 用 SD ネイティブモデルも別途必要 (現 `sd_spi_model.sv` は SPI 専用)。

## 4. 速度見積り

| 方式 | データ幅 × クロック | スループット | 30 MB ロード |
|---|---|---|---|
| 現状 SPI div=1 | 1 bit × 6.75 MHz | ~0.84 MB/s | ~45 s |
| SPI div=0 | 1 bit × 13.5 MHz | ~1.7 MB/s | ~23 s |
| **4-bit DS** | 4 bit × 24.75 MHz | ~12 MB/s | **~2.5 s** |
| 4-bit HS | 4 bit × 49.5 MHz | ~25 MB/s | ~1.2 s |

ただし programmed I/O だと CPU (27 MHz) がデータ FIFO を汲み出す速度が
律速になり得る。**1 ブロック FIFO + `LineBusIf` で DDR3 へ DMA** すれば
4-bit DS の ~12 MB/s を実力で出せる (CPU は転送起動だけ)。

## 5. 代替案 (工数/効果順)

| # | 案 | 工数 | 効果 | 備考 |
|---|---|---|---|---|
| a | **SPI div=0 (13.5 MHz)** | 1 行 | ~2x (→23 s) | `sd_init(255,0)`。即可、要再合成 |
| b | **イメージ縮小 (rootfs)** | buildroot 設定 | 比例 (30→8 MB で ~4x) | カーネルは数 MB、残りは initramfs |
| c | **マルチブロック CMD18 (SPI)** | 小 | 数 % | ボトルネックはシリアル転送なので薄い |
| d | **SD 4-bit + DMA** | 数日 (新 RTL) | ~15x (→~2.5 s) | 本命だがサブプロジェクト規模 |

## 6. 推奨

- **短期 (今の "Linux が起動する" ゴール)**: a (div=0) + b (rootfs 縮小) の
  組合せが 80/20。起動時 1 回のロードなら十分実用的 (~5-10 s 級)。
- **本命の高速化**: SD 4-bit は「正しい」解で ~15x 効くが、**新規 SD ホスト
  コントローラ + ネイティブ SD モデル + bootrom 書換**の数日規模の作業。
  頻繁な再起動やデモで速いブートが要るなら着手価値あり。着手時は:
  - `SdHostCtrl` を `LineBusIf` マスタにして DDR3 へ直接 DMA (programmed I/O
    の律速を回避)。
  - クロックは既存の 297 MHz rPLL から 24.75 MHz を分周。
  - ピンは M7 (D1) / M10 (D2) を追加、D3 は CS ではなくデータ線に、CMD は
    双方向 IOBUF に。D15 でカード検出。
  - 検証は DDR3 と同様、まずネイティブ SD 振る舞いモデルで指向テスト。

## 参考

- 物理: `Tang_Primer_20K_SOM_3691_Schematic.pdf` (SDIO 全線の GW2A ピン)
- 現状の SPI 実装: `src/spi_master.veryl`, `eda/cpu_riscv_veryl/src/sw/sdcard.h`
- SD 物理層仕様 (簡易版): SD Association "Physical Layer Simplified Spec"
  (CMD/応答フォーマット、ACMD6 バス幅、CMD6 高速、CRC7/CRC16)
