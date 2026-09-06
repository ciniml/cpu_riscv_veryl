# SdHostCtrl — SD ネイティブ 4-bit ホストコントローラ (設計)

SD ブート高速化のための、SD ネイティブモード (SPI ではない) の最小ホスト
コントローラ。`SpiMaster` (1-bit SPI) を置き換え、**4-bit データ幅**で
ブロックを読む。まず **読出専用** (ブート用途) を実装し、書込は後続。

背景と可否は `doc/sd_4bit_investigation.md`。物理ピンは全 SDIO 線が GW2A に
出ている (D1=M7, D2=M10 追加、D3 は CS ではなくデータ線、CMD は双方向)。

## 1. インタフェース

```
SdHostCtrl (
  i_clk, i_rst,
  bus: BusIf::slave,          // 制御レジスタ (CPU から)
  // SD 物理 (双方向は out/oe/in で分離、wrapper が IOBUF)
  o_sdclk,
  o_cmd, o_cmd_oe, i_cmd,     // CMD 線 (双方向)
  o_dat[4], o_dat_oe, i_dat[4],// DAT0-3 (双方向、oe は 4 線共通)
  i_cd,                       // カード検出 (アクティブ L)
)
```

CMD/DAT の双方向は DDR3 の DQ と同じ流儀 (out/oe/in を出し、FPGA wrapper で
`IOBUF`、Verilator では簡易モデル)。

## 2. レジスタマップ (BusIf、既定 0xA000_3000)

| Off | 名前 | R/W | 内容 |
|---|---|---|---|
| +0x00 | ARG | W | 32-bit コマンド引数 |
| +0x04 | CMD | W | コマンド発行 (書込でトリガ): [5:0] index、[7:6] resp (0=なし,1=R1/R3/R6/R7 48bit,2=R2 136bit)、[8] data=1 で応答後に 512B 読出 |
| +0x08 | STATUS | R | [0] busy、[1] cmd_done、[2] data_done、[3] resp_crc_err、[4] resp_timeout、[5] data_crc_err、[6] card_detect(=!i_cd) |
| +0x0C | RESP0 | R | 応答 [31:0] (R1: カードステータス 32bit / R3: OCR / R2: 下位) |
| +0x10 | RESP1 | R | 応答 [63:32] (R2) |
| +0x14 | RESP2 | R | 応答 [95:64] (R2) |
| +0x18 | RESP3 | R | 応答 [127:96] (R2、CID/CSD 上位) |
| +0x1C | CTRL | R/W | [7:0] clkdiv (SDCLK 周期 = 2*(clkdiv+1) clk、リセット 255)、[8] wide (1=4-bit) |
| +0x20 | DATA | R | ブロックバッファから 32-bit を読む (読む毎に index 自動++、data コマンドで 0 リセット) |

- **R1 応答**: 48bit の内、カードステータス 32bit を RESP0 に。CRC7 検証 →
  resp_crc_err。
- **R2 応答**: 136bit の内、127bit の CID/CSD を RESP0..3 に。
- **R3 応答 (OCR)**: CRC は無効 (1111111) なので CRC 検証をスキップし OCR
  32bit を RESP0 に。ソフトが resp 種別で判断。
- **ブロックバッファ**: 128 語 (512B)。data=1 のコマンドで DAT スタートビット
  待ち → 4-bit ニブル単位で 1024 ニブル受信 → 各 DAT 線の CRC16 検証 →
  data_crc_err。CPU は DATA を 128 回読んで DDR3 へ書く。

## 3. SDCLK とサンプリング

単一クロックドメイン (i_clk) で SDCLK をトグルレジスタとして生成
(SpiMaster と同流儀)。SDCLK 立上りで CMD/DAT 入力をサンプル、立下りで
CMD/DAT 出力を更新 (カードは立上りで host がサンプルできるよう駆動)。
init は clkdiv 大 (~400kHz 未満)、転送は clkdiv 小。i_clk=27MHz なら
clkdiv=0 で 13.5MHz、clkdiv=1 で 6.75MHz。より速くするには PLL 由来の
専用クロックを別途 (将来)。

## 4. コマンド/応答 FSM

```
IDLE --(CMD 書込)--> CMD_TX (48bit を CMD へ、CRC7 を直列生成)
      --> resp==0 ? DONE
      --> CMD_RESP (CMD の start bit=0 を待ち、48 or 136 bit 受信、CRC7 検証)
      --> data==0 ? DONE
      --> DATA_WAIT (DAT0 の start bit=0 を待つ、タイムアウト付き)
      --> DATA_RX (4-bit × 1024 ニブル + CRC16×4 を受信、バッファへ)
      --> DONE (STATUS 更新)
```

- 48bit フレーム = {0,1, index[5:0], arg[31:0], crc7[6:0], 1}。
- CRC7 poly x^7+x^3+1 (0x09)、先頭 40bit に対して。関数で組合せ生成。
- 応答受信: CMD を入力にし、start bit 検出後に N-1 bit をシフトイン。
- CRC16 poly x^16+x^12+x^5+1 (0x1021)、DAT 各線独立に受信ビット列へ。

## 5. 初期化シーケンス (ソフト = bootrom の新 sdcard 実装)

SPI と違い CS 無し・CMD7 選択・4-bit 幅設定が要る:

```
CMD0            GO_IDLE (resp なし)
CMD8 0x1AA      SEND_IF_COND (R7)
(CMD55+ACMD41 0x40FF8000) ループ until busy ビットが立つ (R3/R1)  ; HCS
CMD2            ALL_SEND_CID (R2)
CMD3            SEND_RELATIVE_ADDR (R6) → RCA を得る
CMD9 (RCA)      SEND_CSD (R2、任意: 容量)
CMD7 (RCA)      SELECT_CARD (R1b)
ACMD6 0x2       SET_BUS_WIDTH=4bit (CMD55(RCA)+ACMD6)
CMD6 (任意)      SWITCH 高速 (今は省略)
CMD16 512       SET_BLOCKLEN (SDHC は無視)
--- 以降 ---
CMD17 <addr>    READ_SINGLE_BLOCK (R1 + 512B データ)   ; addr は SDHC=block, SDSC=byte
```

SDSC/SDHC のアドレッシングは SPI 版と同じく OCR CCS で判定。

## 6. 検証

- Verilator 用 **SD ネイティブ 4-bit 振る舞いモデル** (`sim/sd/sd_sd_model.sv`
  新規): CMD 線の 48bit コマンド + CRC7 を解釈、応答を CMD に駆動、DAT に
  4-bit ブロック + CRC16 を駆動。init/CID/RCA/bus-width/read をサポート。
- 指向テスト `test_sd_host` (`src/tb_*.veryl`): SdHostCtrl 単体で init →
  CMD17 → ブロック内容照合。
- TopDdr3 統合後 `test_top_ddr3_sdboot` を SD ネイティブモデルで通す。

## 7. 段階 (sim 完了、実機待ち)

1. ✅ **SdHostCtrl**: レジスタ IF、SDCLK、コマンド TX/RX (CRC7)、4-bit
   データ RX (CRC16)、読出専用。RESP0=frame[39:8] (ペイロード整列)。
2. ✅ **`sd_4bit_model` + `test_sd_host`**: 単体検証。マルチブロックの位相
   ずれ (データ後に end ビット分の余分エッジ) を修正。
3. ✅ **統合**: DMemDecoder に SD4 スロット (0xA000_8000)、TopDdr3 に
   SdHostCtrl + native-SD ピン、wrapper + pins.cst (CLK N10 / CMD R14 /
   DAT0-3 M8,M7,M10,N11 / CD D15、CMD/DAT IOBUF)。native-SD ドライバ
   `sdcard_sd.h` (init CMD0/8/ACMD41/CMD2/3/7/ACMD6/CMD16 + 4-bit CMD17)。
   bootrom を native SD 化。`test_top_ddr3_sd4` (CPU→SdHostCtrl→read) と
   `test_top_ddr3_sdboot` (native bootrom で SD→DDR3→ジャンプ) が PASS。
4. ⬜ **実機**: 合成 (IOBUF 配置確認) → 実機で SD 4-bit ブート + 速度測定。
   将来: 書込、高速モード (CMD6)、DDR3 への DMA。
