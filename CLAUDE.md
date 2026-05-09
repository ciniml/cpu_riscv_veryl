# riscv-veryl

Veryl による RISC-V **RV32IC** CPU コアの実装 (RV32I + Zicsr + C 圧縮命令拡張)。
元実装: `../seccamp_riscv_cpu` (Chisel)

## プロジェクト構成

```
src/                       Veryl ソースファイル
target/                    veryl build の生成物 (SystemVerilog) — git 管理外
external/                  外部 Veryl パッケージ (path 依存) — 例: dvi_out
doc/                       設計ドキュメント・ポーティング方針
eda/cpu_riscv_veryl/       Tang Nano 9K (Pmod) 向け Gowin 合成プロジェクト
eda/local.mk               (gitignored) ローカル環境向けの上書き — GW_SH 等
eda/local.mk.example       上記のテンプレート
```

## ツールチェーン

- **Veryl** 0.20+ — `veryl build` で SystemVerilog を生成
- **verilator** — シミュレーション
- **Gowin GowinSynthesis 1.9.11.03_edu** — Tang Nano 9K (GW1NR-9C) 合成
- パスが通っている: `~/.cargo/bin/veryl`

## よく使うコマンド (Makefile 経由を推奨)

リポジトリルートで:

```sh
make fmt            # フォーマット
make check          # 型・構文チェック
make build          # SV 生成 (target/ へ出力)
make test           # テスト実行
make verify         # check + build + test を一括実行
make riscv-tests-test  # riscv-tests rv32ui-p-* を全実行
make kanata TEST=add   # 単一テストを Kanata パイプライントレース付きで実行
```

FPGA 合成 (Tang Nano 9K Pmod):

```sh
cd eda/cpu_riscv_veryl
make            # 合成 (build/tangnano9k_pmod/impl/pnr/cpu_riscv_veryl.fs)
make rebuild    # クリーンしてから再合成
make run        # bitstream を SRAM へ書き込み
make deploy     # bitstream を Flash へ書き込み
```

ローカル環境固有の値 (`RISCV` ツールチェーンパス、`VERYL` バイナリ、
`RT` riscv-tests のソースパス、`GW_SH` Gowin shell、`OPENFPGA_LOADER`、
`PROGRAMMER_CABLE` 等) はプロジェクトルートの `local.mk` に集約する
(gitignored)。テンプレートは `local.mk.example` を参照。

書式は `KEY=value` (Make の `:=` ではなく) で、絶対パスのみ使用すること
— このファイルは `make` (`-include local.mk`) と `tools/*.sh`
(`. ./local.mk`) の両方から読まれる。

旧 `eda/local.mk` も後方互換性のため引き続き読込まれるが、新規設定は
ルートの `local.mk` にまとめる方を推奨。

## ポーティング対象

`../seccamp_riscv_cpu` の Chisel 実装 (RV32I 5段パイプライン) を Veryl に移植する。
現状の主要コンポーネント:

- `Core` — 5段パイプライン RV32IC + Zicsr (`src/core.veryl`)。IF 段で
  `CDecoder` が 16-bit 圧縮命令を 32-bit 等価に展開し、その後の ID/EX/MEM/WB
  は既存の RV32I パイプラインを流用。32-bit 命令が word 境界をまたぐ
  (PC[1]=1 ケース) は IF 内の 2 サイクル straddle FSM で吸収。
- `CDecoder` — 16-bit 圧縮命令の展開器 (`src/c_decoder.veryl`)。pure
  combinational、illegal C 命令は BUBBLE 相当を返す。
- `Memory` — 4 バイトレーン構成のデュアルポートメモリ (`src/memory.veryl`)
- `DMemDecoder` — Memory / GPIO / UART / SysInfo / TextConsole を切り分けるバスデコーダ (`src/dmem_decoder.veryl`)
- `Gpio` — メモリマップ 32 ビット出力 (`src/gpio.veryl`)
- `UartTx` / `UartRx` / `Uart` — 8N1 UART + 16 段 TX/RX FIFO (`src/uart_*.veryl`)
- `SysInfo` — フリーランニングサイクルカウンタ + クロック周波数定数 (`src/sys_info.veryl`)
- `TextConsole` — 40×22 文字コンソールの CPU 側ペリフェラル (`src/text_console.veryl`)。
  CPU バス書込を char-RAM 書込ポートのパルス信号に変換するだけ。実体の
  char RAM (dual-clock dual-port BSRAM) と 8×8 ASCII フォント ROM、
  1280×720 タイミング生成、ピクセルパイプラインは FPGA wrapper 側の
  `text_console_renderer.sv` にあり、出力は `dvi_out` (Veryl 依存、
  `external/dvi_out/`) → OSER10 ×4 → TMDS。

詳細は `doc/` 以下を参照。

## アドレスマップ (`Top` 既定)

```
0x0000_0000 .. 0x0000_1FFF    Memory       (8 KiB)
0xA000_0000 .. 0xA000_003F    Gpio         (+0x0: OUT R/W, +0x4: IN R/O)
0xA000_1000 .. 0xA000_1007    Uart         (+0x0: DATA,  +0x4: STATUS)
0xA000_2000 .. 0xA000_2007    SysInfo      (+0x0: CYCLE, +0x4: FREQ)
0xA000_4000 .. 0xA000_4FFF    TextConsole  (40×22 cells, char + 4bit fg/bg)
```

Gpio レジスタ:

- `+0x0` OUT (R/W): `o_out` を駆動。FPGA wrapper では下位 6 bit が
  オンボード LED (active-low) に出る。
- `+0x4` IN  (R/O): `i_in` の値をそのまま返す。Tang Nano 9K Pmod では
  `[7:0]` に Pmod ベースボード上の 8 つの push スイッチ (LVCMOS15,
  pins 79..86) が割り当てられ、wrapper 側 2 段 FF 同期化器を通って
  CPU 側に届く。スイッチは押下時アクティブロー (上位 24 bit は 0)。

UART レジスタは seccamp_riscv_cpu の `IORegister` 互換:

- `+0x0` 書込: TX FIFO へ 1 バイト push (バイトストローブ[0] 必須)
- `+0x0` 読出: `{15'b0, rxValid, 8'b0, rxData[7:0]}` — 読出と同時に RX FIFO を pop
- `+0x4` 読出: `{30'b0, rxValid, txReady}`

UART RX FIFO 非空は `MEIP` (`mip.meip`) として CPU に割込通知される。

SysInfo レジスタ (R/O):

- `+0x0` CYCLE: リセット解除後から毎クロック +1 する 32 ビットカウンタ
  (約 159 秒で 27 MHz でラップ — ソフト側でラップ処理を行うこと)
- `+0x4` FREQ : `Top` の `CLOCK_FREQ_HZ` パラメータ値 (Hz)。FPGA 上では
  Tang Nano 9K の 27 MHz オンボードクロックを反映 (`32'd27_000_000`)。

TextConsole (DVI 文字コンソール、40 列 × 22 行、カラー対応):

- 各セルは **2 バイト**: 低位 = ASCII char、高位 = attr (`{bg[3:0], fg[3:0]}`)。
- アドレス計算:
  ```
  byte_addr = 0xA000_4000 + (row << 7) + (col << 1) + plane
    plane = 0 → char バイト
    plane = 1 → attr バイト
  ```
  CPU は **SB を 2 回** で 1 セルを更新する。SH/SW は HW でレーン 1 つしか拾わないため未対応。
- col >= 40 や row >= 22 の領域 (ストライド 64 セル / 128 byte の余り) に書いても表示には反映されない。
- attr のフォーマット (`{bg, fg}`、各 4 bit IRGB): bit3=明度、bit2=R、bit1=G、bit0=B → 16 色 (CGA / VGA 互換):
  ```
  0 黒          4 暗赤        8 暗灰         C 明赤
  1 暗青        5 暗紫        9 明青         D 明紫
  2 暗緑        6 黄/茶       A 明緑         E 明黄
  3 暗シアン    7 薄灰        B 明シアン     F 白
  ```
  各チャンネル: I=0 → bit=AA/00、I=1 → bit=FF/55。
- char/attr RAM はリードバックで **最後に書いた 1 バイト** を返すだけで、実際の RAM 内容は返さない (読み戻しが必要なら CPU 側でシャドウすること)。
- 表示は 1280×720 @ 60 Hz。各グリフは 32×32 px (8×8 ASCII フォントを 4× 拡大)。
- 電源投入直後の char/attr 内容は不定 (Gowin BSRAM は config で 0 になることが期待されるが要実機確認)。ユーザコードの最初の `console_clear` で意図した attr (例: 白文字/黒背景) で全セルを塗りつぶすこと。

## bootrom メモリレイアウト / UART ブートローダ

8 KiB BSRAM の配置 (新レイアウト):

```
0x0000 .. 0x000F : bootrom .isr_vector (リセットベクタ — j _boot_start)
                    ↑ FPGA config 直後はここに 4B のジャンプが入る
                    ↑ UART ロード後はユーザの reset stub に上書きされる
0x0010 .. 0x0FFF : ユーザプログラム .text/.rodata/.data ロード領域
                    (合計 4080 B 以下、bootrom 起動直後はゼロ埋め)
0x1000 .. 0x1FFF : bootrom .text/.rodata/.data/.bss + bootrom 動作中スタック
                    ↑ ユーザコード起動後はユーザの .bss + スタックが乗る
```

リセット (PC=0x0000) 直後の挙動はその時点の BSRAM 内容に依存する:

- 電源投入直後 → bootrom の `.isr_vector` が `j _boot_start` (= 0x1000+) で
  bootrom main を起動。
- UART ロード後 → ユーザの reset stub (sp 設定 + .bss クリア + j main) で
  ユーザコードを再起動 (BSRAM はソフトリセットでクリアされない)。
- bootrom に戻りたいときは FPGA を再 config (`make run` 再実行)。

bootrom はメインループで LED を 250 ms 毎にローテーションしつつ UART を
ポーリングし、`"LOAD"` (4 byte magic) を受信するとダウンロードモードに入る。
プロトコル:

```
PC → MCU: "LOAD"
MCU → PC: "READY\r\n"
PC → MCU: <little-endian u32: length> <length bytes>
MCU → PC: "OK\r\n"   (成功 — 0x0000 にジャンプ)
          "ERR\r\n"  (length 0 または 4 KiB 超)
```

ホスト側送信スクリプト: `eda/cpu_riscv_veryl/tools/uart_load.py`
(pyserial 必須)。

```sh
./eda/cpu_riscv_veryl/tools/uart_load.py /dev/ttyUSB1 prog.bin
```

ユーザプログラムは `0x0000` 始まりでリンクする必要がある。テンプレート
として `eda/cpu_riscv_veryl/src/sw/user.ld` を共有のリンカスクリプトとして
用意しており、`.text.init` セクションに先頭の entry 関数を配置する規約。
ユーザの `.bss` は HIGH 領域 (0x1000-0x1FFF) に配置されるため、entry stub で
`_bss_start.._bss_end` をゼロクリアしてから `main` を呼ぶ必要がある (既存
サンプルの `start()` を参照)。スタックは `sp = 0x2000` に設定して下方向に
伸ばす (上位 4 KiB を BSS+スタックで共有)。

サンプルユーザプログラム:

- `user_blink.c` — bootrom と逆方向に LED を回すだけ。
- `user_console.c` — DVI テキストコンソール (40×22) にバナー、印字可能
  ASCII 一覧、四角フレーム、CPU クロック値、ティック/サイクルカウンタを
  表示する。`*(volatile uint8_t*)(0xA000_4000 + (row<<6) + col)` への
  バイト書込み API の使用例。

ビルド + 転送ターゲット:

```sh
cd eda/cpu_riscv_veryl
make user_blink                       # src/sw/user_blink.bin を生成
make user_blink-load PORT=/dev/ttyUSB1  # ↑ を bootloader 経由で送信

make user_console                     # src/sw/user_console.bin を生成
make user_console-load PORT=/dev/ttyUSB1
```

`PORT` を省略すると `/dev/ttyUSB1` (Tang Nano 9K の 2 番目の FTDI I/F)。

## 合成上の注意点 (Gowin GW1NR-9C)

- `regfile` (`src/core.veryl:35`) には `#[sv("syn_ramstyle=\"registers\"")]` を付与。
  全リセット + 2 個の非同期読出ポート構成は GowinSynthesis 1.9.11.03_edu の RAM
  推論をクラッシュさせるため、強制的に FF へ落とす必要がある。
- `Memory` は SUG550E §5.16 Example 3 (`rw_check`) のスタイルで書く。2R+1W は
  GW1NR-9C では DPB に推論できず 8 BSRAM (4 レーン × 2 SDPB ミラー) になるが、
  プリミティブを直接インスタンス化しない範囲ではこれが最小。
- gw_sh は CLI 起動でも Qt を要求するので `QT_QPA_PLATFORM=offscreen` 必須
  (`eda/build_gowin.mk` で対応済み)。

## 命名規則

Veryl の規約に従い `snake_case` を使用。
Chisel の `camelCase` 識別子は対応する `snake_case` に変換する。

新規ファイルを `src/` に追加した場合は、FPGA 合成プロジェクト
`eda/cpu_riscv_veryl/project.tcl` の `add_file` 列にも追加することを忘れない
(Makefile 経由で `veryl build` は自動だが、project.tcl は手動更新)。
