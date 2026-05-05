# cpu_riscv_veryl — Tang Nano 9K 向け論理合成プロジェクト

[src/top.veryl](../../src/top.veryl) で定義した synthesizable Top を Gowin GW1NR-9C
(Tang Nano 9K) 向けに合成し、オンボード LED に CPU 制御の点滅パターンを表示する
最小デザイン。

## 構成

```
eda/
├── build_gowin.mk             共通の Gowin ビルドルール
├── targets/
│   └── tangnano9k_pmod/       ターゲット定義 (デバイス品番、loader 引数)
└── cpu_riscv_veryl/
    ├── Makefile               プロジェクトの Makefile (build_gowin.mk を include)
    ├── project.tcl            gw_sh 用合成スクリプト
    └── src/
        ├── tangnano9k_pmod/
        │   ├── top.sv         Tang Nano 9K 向け FPGA トップ (Veryl-Top をラップ)
        │   ├── reset_seq.sv   リセットシーケンサ
        │   ├── pins.cst       ピン制約
        │   └── timing.sdc     タイミング制約
        └── sw/
            ├── bootrom.c      LED 点滅プログラム
            ├── link.ld        リンカスクリプト (0x00000000 開始, 8 KiB)
            └── Makefile       hex 生成 (riscv64-unknown-elf-gcc)
```

## アドレスマップ

CPU の `Top` モジュール ([src/top.veryl](../../src/top.veryl)) の DMemDecoder で
ルーティングされる:

| 領域 | 範囲 | サイズ | 内容 |
|------|------|-------|------|
| 命令/データメモリ | 0x0000_0000 .. 0x0000_1FFF | 8 KiB | bootrom.hex を `$readmemh` で初期化 |
| GPIO | 0xA000_0000 .. 0xA000_003F | 64 B | OUT register (R/W、+0x0) → on-board LED へ |

CPU リセットベクタも 0x0000_0000。

## ピン (Tang Nano 9K)

- `clock` (P52, LVCMOS33) — 27 MHz オンボードクロック
- `button_s2` (P3, LVCMOS33) — リセット (active-low)
- `led[5:0]` (P10/11/13/14/15/16, LVCMOS18) — オンボード LED (active-low)

## ビルド・書き込み

事前に必要なツール:

- Gowin EDA (gw_sh が PATH 上にあること)
- `riscv64-unknown-elf-gcc` 8.x 以降 (デフォルト位置: `~/riscv64-unknown-elf-gcc/`)
- `openFPGALoader` (デフォルトは openFPGALoader 経由で書き込み)
- `veryl` 0.20.0 以降

### bitstream 生成

```sh
cd eda/cpu_riscv_veryl
make           # veryl build → bootrom ビルド → gw_sh で合成 → bitstream 生成
```

成果物: `build/tangnano9k_pmod/impl/pnr/cpu_riscv_veryl.fs`

### SRAM 書き込み (一時的に試す)

```sh
make run
```

### Flash 書き込み (永続)

```sh
make deploy
```

### gowin programmer_cli を使う場合 (openFPGALoader を使わない)

```sh
USE_OPENFPGA_LOADER=0 make run
```

### クリーンアップ

```sh
make clean
make -C src/sw clean
```

## 動作

リセット解除後、CPU が bootrom を実行して GPIO に約 0.6 秒周期で 6 ビットの 1 が
左シフトされる値を書き込む。on-board LED は active-low なので「1 つだけ消えて
他が点灯する LED が左へ移動」する。

`o_exit` (CPU の ECALL) が 1 になると `cpu_clock` が止まり、LED の表示が固定される。
今回の bootrom は無限ループで ECALL を発行しないため、LED はずっと動き続ける。

## メモリ初期化のしくみ

合成時に `riscv_core_Memory` の `$readmemh(INIT_FILE, mem)` が呼ばれ、Gowin BSRAM
の初期データとしてコンパイルされる。`INIT_FILE` は FPGA wrapper top.sv で
`"../../src/sw/bootrom.hex"` と指定しており、これは `gw_sh` が
`build/tangnano9k_pmod/` をカレントとして起動するため有効になるパス。

bootrom が更新されると `make` が hex を再生成して合成を走らせる。

## 制限・既知の事項

- 現状 UART やその他 I/O は接続していない。GPIO 経由の LED のみ。
- リセットは button_s2 (active-low、3 段同期) → reset_seq (16 段) → core/`i_rst`
  (active-high 同期) と整形している。

## 合成リソース使用量 (1.9.11.03_edu, Tang Nano 9K, GW1NR-9C, MEM_WORDS=2048)

| Resource    | Usage     | Utilization |
|-------------|-----------|-------------|
| Logic       | 3496/8640 | 41 %        |
| Register FF | 1774/6480 | 28 %        |
| BSRAM       | 8/26      | 31 %        |

8 BSRAM = 4 byte-lane × 2 mirror (imem 用 / dmem 用)。

## 合成のためのハマりポイント

1. **regfile を flop 推論に固定**: 32×32-bit のレジスタファイルを RAM 推論
   させると Gowin がクラッシュ。Makefile が
   `/*synthesis syn_ramstyle="registers"*/` を post-process で注入して回避。
2. **メモリは byte-lane に分割**: 32-bit RMW 書き込みパターンは Gowin の
   BSRAM 推論を阻害して flop 化 (DFF 50K で資源不足に)。4 つの 8-bit 配列に
   分け、各レーンに専用 write enable を付ける。
3. **2-port SDPB をミラーで構築**: 1 つの BSRAM 配列に 2 read + 1 write を
   実装すると DPB として推論され `WRITE_MODE0=2'b10 (read-before-write)` が
   選ばれるが、GW1NR-9C の DPB はこのモードを未サポート (PA2122 エラー)。
   imem 用 / dmem 用に **ミラーされた SDPB** (1 read + 1 write) として
   実装し、dmem 書き込みを両方に同時適用する形にした。
4. **`$readmemh` は `initial` に**: `if_reset` 内の `$readmemh` は Gowin が
   無視するため (EX3858 警告)、`embed (inline) sv` で `initial` ブロック
   ＋ `generate if` でパラメータ条件付きの初期化に変更。
5. **ループ展開上限**: simulation 用の 32-bit hex を for-loop で 4 lane に
   展開する経路は MEM_WORDS=2048 のとき Gowin の 2000 ループ展開上限を
   超えるため、合成時は per-lane の hex (`bootrom_0..3.hex`) を直接読み込む。
6. **ピンバンク電圧**: Tang Nano 9K では `button_s2` (P3) と LEDs
   (P10..P16) が同じ 1.8V バンク。両方を LVCMOS18 に揃える必要がある
   (button を LVCMOS33 にすると CT1136 エラー)。
