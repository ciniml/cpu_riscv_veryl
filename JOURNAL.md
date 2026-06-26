# 開発ジャーナル

Veryl 移植版 RISC-V コアに、Tang Nano 9K Pmod 上で動く周辺機器 (DVI 出力、
テキストコンソール、GPIO 入出力、UART、SysInfo) と RV32C 圧縮命令拡張を
順次追加していった作業ログ。`doc/journal.md` は個別バグ・設計判断の深掘り、
こちらは時系列のマイルストーン一覧。

## 2026-05-09: DVI 出力対応

seccamp の `ethernet_dvi` を参照して 1280×720 @60Hz の DVI/HDMI 出力を追加。

- `fpga_samples/rtl/dvi_out` (Veryl 実装の TMDS エンコーダ) を
  `external/dvi_out/` に丸ごとコピーし、`Veryl.toml` の `[dependencies]` に
  path 依存として登録。`veryl build` で SV が自動生成される。
- seccamp から `test_pattern_generator.sv` (色バー + 数字オーバーレイ) と
  `gowin_rpll_dvi` / `gowin_rpll_ser` の Gowin PLL IP をコピー
  (27 MHz → 74.25 MHz pixel clock、× 5 で OSER10 用 371.25 MHz)。
- 新規 Veryl `Dvi` (`src/dvi.veryl`) を 0xA000_3000 に追加し、CPU から
  32 bit BCD タイマー値を書き込めるようにして TPG の `timer_values` 入力に
  渡す。CDC は FPGA wrapper 側で 2 段 FF。
- TMDS ピン (`tmds_clk_p`, `tmds_data_p[2:0]`) を `pins.cst` に追加
  (Tang Nano 9K の 69,68 / 71,70 / 73,72 / 75,74、LVCMOS33D)。

コミット: `12624e7`

## 2026-05-09: テキストコンソール (40×22) + GPIO IN

VRAM 容量が足りないので「フォント ROM + char RAM」式のキャラクタ表示に
切り替え。あわせて Pmod ベースボードのスイッチを CPU から読めるように。

- TPG と Dvi モジュールを廃止 → `TextConsole` (`src/text_console.veryl`) +
  `text_console_renderer.sv` (FPGA wrapper 配下、SV のまま) を新規実装。
- 8×8 ASCII フォント (128 chars × 8 byte = 1024 B)、stride 64 セル
  (1408 B/22 行)。
- 当初は TTF (DejaVuSansMono-Bold 9px) を PIL でラスタライズして
  fonts_ascii.hex を作っていたが、視認性のため最終的に
  `dhepper/font8x8` (Public Domain) をベンダリングして変換するスクリプトに
  差し替え (`gen_ascii_font.py`、bit-reverse で LSB-first → MSB-first)。
- `Gpio` を拡張して `+0x4 IN` を追加。FPGA wrapper で `switch_in[7:0]`
  (LVCMOS15, pins 79..86) を 2 段 FF 同期化して `i_gpio_in[7:0]` に
  接続。`user_console` に SW7..SW0 表示を追加。

コミット: `3123635`, `2ec8a2a`

## 2026-05-09: カラー属性 + サンプルプログラム拡充

CGA / VGA 互換の 16 色 (IRGB 4 bit) を per-cell で出せるよう拡張。
合わせてユーザサンプルを増設。

- 1 セル = 2 byte (char + attr)。attr = `{bg[3:0], fg[3:0]}`。
- アドレス: `(row << 7) | (col << 1) | plane` (plane 0=char, 1=attr)、
  CPU からは SB を 2 回で 1 セル更新。
- Renderer 側に `attr_ram` を追加 (BSRAM +1 ブロック) + パイプラインに
  `attr_p1` を 1 段挟んで font_rom_dout と整合させる。
- パレットは intensity × bit で `00/AA/55/FF` の組合せ
  (CGA 互換)。
- 新サンプル: `user_reversi`, `dhrystone`, `life`, `user_mandelbrot`。
  ファームウェアの CFLAGS は当初 `-march=rv32i` のままだが、後で
  `-march=rv32ic` に切り替え (RV32C 対応後)。

コミット: `62cade9`

## 2026-05-09: RV32C (圧縮命令) 拡張 + LW パイプラインバグ修正

`-march=rv32ic` でユーザコードを 30%程度小さくする目的で C 拡張を実装。
ついでに `doc/cpu_pipeline_bug.md` に書かれていた `user_reversi` の
ハング症状を Verilator でも再現させて修正。

### C 拡張

- 新規 `src/c_decoder.veryl`: 16 bit 圧縮命令 → 32 bit 等価命令への
  純コンビネーショナル展開器。RV32C 全命令 (Q0/Q1/Q2 各 quadrant)
  対応、illegal は BUBBLE を返す。
- `src/core.veryl` IF 段を改修:
  - `hw_first = if PC[1] ? word[31:16] : word[15:0]` で half-word
    取出し
  - `inst_is_32 = (hw_first[1:0] == 11)` で 16/32 判定
  - 32 bit 命令が PC[1]=1 で word を straddle するケースを 2-cycle
    state machine (`if_straddle_pending` + `if_low_buf`) で処理
- `inst_len` パイプライン (id_reg/exe_reg/mem_reg) を追加し、
  JAL/JALR の `WB_PC` で `mem_reg_pc + mem_reg_inst_len` を書き戻し
  (C.JAL は +2、JAL は +4)。
- misa CSR を `MISA_VAL = 0x4000_0104` (MXL=01, I, C) で公開。
- `tools/build_riscv_tests.sh` に rv32uc カテゴリ追加。`.tohost`
  アドレスは ELF から抽出して sidecar (`*.tohost`) に書き出し、
  `gen_tb_riscv_isa.py` がそれを読んで `TOHOST_ADDR` を test 毎に
  パラメータ化 (rv32ui は 0x80001000、rv32uc-p-rvc は 0x80003000)。
- `objcopy --pad-to` を 0x80008000 (32 KiB) に拡げて rv32uc-p-rvc の
  大きな `.text.init` (12 KiB) を収める。

### LW パイプラインバグ (連続 LW)

- `doc/cpu_pipeline_bug.md` の症状を `test/data/lw_chain_test.S` で
  Verilator 上に再現。`s1` レジスタが直前の LW の値で書き戻される
  ことを CORE_TRACE で確認。
- 根本原因: `src/memory.veryl` の `o_dmem_rvalid = dmem_rvalid_q`
  が「前サイクルに ren=1 だった」だけを示し、**アドレス整合**を
  チェックしていなかった。連続 LW の 2 サイクル目で前回 LW の
  rvalid が残り、新しい LW が stall せずに前回のデータを WB に
  書き戻していた。
- 修正: `o_dmem_rvalid = dmem_rvalid_q && (dmem_waddr_q == dmem_waddr)`
  に変更 (imem 側の既存パターンと同形)。
- 新規 `test_lw_chain` を `src/tb_core.veryl` に追加して回帰防止。

コミット: `cf4797c`

## 2026-05-10: ローカル設定ファイル統一 (root local.mk)

環境依存パスが `eda/local.mk` + `eda/cpu_riscv_veryl/src/sw/Makefile` +
`tools/build_riscv_tests.sh` に散らばっていたので、プロジェクトルートの
`local.mk` (gitignored) に集約。

- `KEY=value` 書式 (Make の `:=` ではなく) を採用し、Make
  (`-include local.mk`) と POSIX シェル (`. ./local.mk`) の両方から
  ソースできる形に。
- 既存の `eda/local.mk` も後方互換で残置 (`-include ../local.mk` +
  `-include ../../local.mk` で両方読まれる)。
- `local.mk.example` をテンプレートとしてコミット、`/local.mk` を
  `.gitignore` に追加。

コミット: `6b6add8`

## 2026-05-10: text_console_renderer の Veryl 化

FPGA wrapper 配下に手書き SV で居座っていた `text_console_renderer.sv` を
Veryl に書き直して `src/` 配下へ移設。

- `veryl translate` を試したが、複数 `always_ff @(posedge clk)` や
  `(* ram_style *)` 属性、ネスト if-else を変換できず識別子も削れる
  状態で実用不可。**手書き再実装**。
- 2 クロックドメイン (`'cpu`, `'pix`) をポート毎に注釈。クロス
  ドメインの dual-port RAM アクセス (char_ram / attr_ram の cpu 書込 +
  pix 読出) は `unsafe (cdc) { ... }` ブロックで囲ってドメイン
  チェッカを抑止 (両ポート登録済みの SDPB 想定なのでメタ
  ステビリティ問題はない)。
- font_rom の `$readmemh` だけは Veryl で条件付き `initial` を表現
  できないため `embed (inline) sv` のまま残す。
- 当初 `timescale 1ns/1ps` も embed していたが、他モジュール
  (uart_tx 等) に TIMESCALEMOD 警告 → エラー化が伝播したので削除。
- `eda/cpu_riscv_veryl/project.tcl` を更新: `${RTL_DIR}/text_console_renderer.sv`
  (Veryl 生成) を追加、`${SRC_DIR}/text_console_renderer.sv` (手書き SV)
  を削除。FPGA top.sv のインスタンス名も
  `text_console_renderer` → `riscv_core_TextConsoleRenderer` に変更。

コミット: `bebc3b5`

## 2026-05-10: text_console_renderer のテスト追加

Veryl 化したのでテストも書いた。`src/tb_core.veryl` に 2 件追加:

- **`test_text_console_renderer_timing`**: cpu/pix 別周期 (10 ns / 4 ns)
  で 1 フレーム回し、video_de / hsync / vsync の high cycle 数を期待値
  (921 600 / 30 000 / 8 250) と照合。3 段パイプラインぶんの ±5 サイクル
  許容。
- **`test_text_console_renderer_write`**: CPU 書込ポートを 3 セルに
  パルスし、`dut.char_ram` / `dut.attr_ram` を階層参照で probe して
  plane-select (`char_addr[0]`) と書込が正しく分岐していることを確認。

コミット: `0a9ef72`

最終的なテスト数: **49/49 PASS**。

---

## 関連ドキュメント

- [CLAUDE.md](CLAUDE.md) — プロジェクト全体の概要・アドレスマップ・
  bootrom 仕様
- [doc/journal.md](doc/journal.md) — 個別バグ・設計判断の深掘り
  (UART double-pop、ペリフェラルの combinational ack 化など)
- [doc/cpu_pipeline_bug.md](doc/cpu_pipeline_bug.md) — LW パイプライン
  バグの調査メモ (修正前のスナップショット、上記 2026-05-09 で解決)
- [local.mk.example](local.mk.example) — 環境依存パスのテンプレート
