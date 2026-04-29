# riscv-tests 統合

[riscv-tests](https://github.com/riscv-software-src/riscv-tests) (`rv32ui-p-*`) を本コアの命令網羅検証に使う仕組みを整備した。

## アーキテクチャ

```
              tohost = 1 (PASS) or (TESTNUM<<1)|1 (FAIL)
                            │
                            ▼   dmem write to 0x8000_1000
   ┌────────────────────────────────────────────────┐
   │  RiscvTestHarness (src/riscv_test_harness.veryl)│
   │ ┌──────────────────────────────────────┐       │
   │ │ SimTop  ── debug taps ── tohost monitor│      │
   │ │   (Core + Memory)                     │── done│──→ #[test] block
   │ │                                       │── pass│
   │ │                                       │── fail_code
   │ └──────────────────────────────────────┘── timeout
   └────────────────────────────────────────────────┘
```

riscv-tests のテストは標準的に `tohost` (アドレス `0x8000_1000`) への書き込みで結果を通知する:
- 成功: `tohost ← 1` (`RVTEST_PASS` マクロ)
- 失敗: `tohost ← (TESTNUM<<1)|1` (低位ビット 1 = 完了、上位 = テスト番号)

`SimTop` から dmem 書き込みポート (`o_dmem_addr_dbg`, `o_dmem_wen_dbg`, `o_dmem_wdata_dbg`) を露出し、
`RiscvTestHarness` がこれを監視して結果を判定する。

## ビルドフロー

```
$HOME/repos/seccamp_riscv_cpu/external/riscv-tests/isa/rv32ui/*.S
        │
        │  riscv64-unknown-elf-gcc (-march=rv32i -mabi=ilp32)
        ▼
        *.elf
        │  objcopy -O binary --gap-fill 0 --pad-to 0x80002000
        ▼
        *.bin (8 KB, tohost 領域含む)
        │  od -An -tx4 -w4 -v
        ▼
        test/data/riscv-tests/rv32ui-p-<name>.hex
        │  tools/gen_tb_riscv_isa.py
        ▼
        src/tb_riscv_isa.veryl  (#[test(rv32ui_p_<name>)] が 1 件ずつ)
        │  + Veryl.toml [test] include_files の自動更新
        ▼
        veryl test → 各テストごとに PASS/FAIL を判定
```

## 主要ファイル

| ファイル | 役割 |
|---------|------|
| [src/sim_top.veryl](../src/sim_top.veryl) | dmem 書き込みデバッグポートを追加 |
| [src/riscv_test_harness.veryl](../src/riscv_test_harness.veryl) | tohost 監視 + サイクルタイムアウト判定 |
| [src/tb_riscv_isa.veryl](../src/tb_riscv_isa.veryl) | **自動生成**。各テスト用の `#[test]` ラッパー集 |
| [tools/build_riscv_tests.sh](../tools/build_riscv_tests.sh) | rv32ui の `.S` をクロスコンパイルして hex 化 |
| [tools/gen_tb_riscv_isa.py](../tools/gen_tb_riscv_isa.py) | hex 一覧から tb_riscv_isa.veryl と Veryl.toml を再生成 |
| [Makefile](../Makefile) | `make riscv-tests-test` で全工程を実行 |

## 使い方

```sh
# 環境変数 (デフォルトでも動く)
# RISCV=$HOME/riscv64-unknown-elf-gcc
# RT=$HOME/repos/seccamp_riscv_cpu/external/riscv-tests

make riscv-tests-test    # build + gen + test を一括
# あるいは段階的に:
make riscv-tests-build   # hex のみ生成
make riscv-tests-gen     # tb_riscv_isa.veryl を再生成
make test                # 既存の add/branch テストも含めて実行

# 単体実行 (デバッグ時)
make riscv-tests-one TEST=lui      # rv32ui_p_lui のみ
make riscv-tests-one TEST=p_b      # bne/beq/blt/bge/bltu/bgeu (substr マッチ)
make riscv-tests-gen               # 終わったらフルセットに戻す
```

クリーンアップ:

```sh
make riscv-tests-clean   # hex とテストベンチを削除
make clean               # 上記 + target/ 等も削除
```

## スキップしているテスト

`tools/build_riscv_tests.sh` の `SKIP_RV32UI` / `SKIP_RV32MI` で除外:

| カテゴリ | テスト | 理由 |
|---------|-------|------|
| rv32mi | `lh-misaligned`, `lw-misaligned`, `sh-misaligned`, `sw-misaligned` | 非整列データアクセスのトラップ動作未対応 |
| rv32mi | `ma_addr` | 非整列アドレス系 |
| rv32mi | `shamt` | RV64 specific (シフト量の上位ビット切り詰め検証) |

なお `fence_i` (rv32ui) は FENCE.I 命令を含むが、本コアには命令キャッシュが無いので
FENCE.I は事実上 NOP として動作し、自己書き換えコードもそのまま PASS する。

## 既知の失敗テスト (本コアの未実装機能)

rv32mi のうちビルドした 7 件中、3 件 PASS / 4 件 FAIL。FAIL は本コアの M-mode 実装の
未対応箇所に起因する:

| テスト | TESTNUM | 内容 | 想定原因 |
|-------|---------|------|---------|
| `rv32mi-p-illegal` | 2 | `.word 0` で illegal-instruction トラップ発生を期待 | 不正命令例外の未実装 |
| `rv32mi-p-mcsr`    | 2 | `misa` CSR 読出 | `misa` CSR 未実装 |
| `rv32mi-p-ma_fetch` | 2 | 命令フェッチアドレス不整合トラップ | misaligned-fetch 例外未実装 |
| `rv32mi-p-sbreak`  | 2 | `ebreak` で breakpoint トラップ | `ebreak` トラップ未実装 |

これらは本コアの M-mode 拡張で解決すべき項目で、現状の `Zicsr + ECALL + MRET` の
範囲では再現できない。後追いで実装する場合は [src/core.veryl](../src/core.veryl) の
CSR ステージと例外パスを拡張する。

## トラブルシュート

### TIMEOUT
- `RiscvTestHarness` のデフォルトは 100,000 cycle。長時間実行が必要なテストは
  `gen_tb_riscv_isa.py` 側で個別に増やすか、ハーネスのデフォルトを上げる。

### FAIL: code=0xNN
- `code` は riscv-tests の `RVTEST_FAIL` が `tohost` に書き込んだ値
- `(code - 1) / 2` がテスト番号 (TESTNUM)。例: code=0x55 → TESTNUM 42
- 該当テストの `.S` を `riscv-tests/isa/rv32ui/<name>.S` で開き、TESTNUM の箇所を確認
- VCD を取りたい場合: `~/.cargo/bin/veryl test --wave`

### `$readmemh: file not found`
- ホストの絶対パスを使っていないかを確認。Veryl.toml の `[test] include_files` に
  追加されたファイルだけが一時実行ディレクトリにコピーされる。
- `gen_tb_riscv_isa.py` が `Veryl.toml` を再生成するので、テスト追加・削除時は
  必ず `make riscv-tests-gen` を走らせる。

## Kanata パイプライン可視化トレース

[onikiri2](https://github.com/onikiri/onikiri2) の Kanata 形式
([フォーマット仕様](https://github.com/onikiri/onikiri2/wiki/%E3%83%AD%E3%82%B0%E3%81%AE%E3%83%95%E3%82%A9%E3%83%BC%E3%83%9E%E3%83%83%E3%83%88))
のログを `[src/core.veryl](../src/core.veryl)` の `+define+KANATA_TRACE` 経由で出力できる。
出力ファイルは onikiri2 / [Konata](https://github.com/shioyadan/Konata) でビジュアル表示できる。

### ステージ表現

| Kanata ステージ | 本コアの対応 |
|---------|---------|
| `D` | ID (デコード) |
| `X` | EX (実行) |
| `M` | MEM (メモリアクセス) |
| `W` | WB (ライトバック) |

IF ステージは独立した `S/E` ペアではなく `I` (instruction) 命令の発行直前の暗黙状態
として扱う (kid は IF/ID ラッチ時に割り当てるため)。

### 使い方

```sh
# 単体テストを Kanata トレース付きで実行
make kanata TEST=p-add.h KANATA_LOG=$(pwd)/kanata.log
# ↑ TEST はファイル名サブストリング。`p-add.h` は rv32ui-p-add.hex のみマッチ。
#   `p-add` だと rv32ui-p-addi.hex も含まれる点に注意。

# 出力は per-test に分かれる:
#   kanata.TOP.rv32ui_p_add.dut.dut.core.log   ← 目的のテスト
#   kanata.TOP.test_add.dut.core.log           ← 旧 add_test (常に走る)
#   kanata.TOP.test_branch.dut.core.log        ← 旧 branch_test
```

`%m` 展開でモジュール階層名がファイル名に埋め込まれるため、複数テストが
同時実行されても上書きされない。

### 内部実装

- `[src/core.veryl](../src/core.veryl)` でパイプライン各段に `_kid` (Kanata ID) フィールドを追加し、
  `next_kid` カウンタを命令フェッチごとに加算
- `+ifdef KANATA_TRACE` の `embed sv` ブロックがクロックエッジ毎にステージ間遷移を検出し
  `I / L / S / E / R / C` コマンドをファイルへ書き込む
- `KID = 0` を BUBBLE 用に予約 — フラッシュされた命令や空きスロットは
  `S/E` を発行しない
- フラッシュ検出: あるステージに居た kid が次サイクルで消え、かつ次段にも
  到達していない場合 → `R kid kid 1` (flush) を発行

### 実装上の注意

- Kanata の `C` (cycle) コマンドは毎サイクル `C\t1` を発行する単純実装。
  サイクル 0 の絶対時刻は `C=\t0` で宣言。
- 本コアは命令メモリが 2 サイクル目から有効になるため、IF ステージでの
  フェッチごとに 1 サイクル空きが入る。Kanata 表示でも反映される。
- 分岐命令の後続 BUBBLE はそもそも kid が割り当てられていないため、
  `R type=1` (flush) は出にくい。
- 大量の I/O が発生するため、フルスイートでなく単体テストでの利用を推奨。

## リタイア命令トレース (`+define+CORE_TRACE`)

[src/core.veryl](../src/core.veryl) の WB ステージに、`CORE_TRACE` マクロが定義された
ときだけ有効になる `$display` 文を仕込んである。

```sv
`ifdef CORE_TRACE
    always_ff @(posedge i_clk) begin
        if (i_rst == 1'b0 && wb_reg_rf_wen == 1'd1 /* REN_S */) begin
            $display("[CORE] pc=%h x%0d <- %h",
                     wb_reg_pc, wb_reg_wb_addr, wb_reg_wb_data);
        end
    end
`endif
```

WB ステージの `wb_reg_rf_wen == REN_S` が立っているサイクルだけ、PC / 書き戻し先レジスタ /
書き戻し値を出力する。BUBBLE (`addi x0,x0,0`) も REN_S なので空サイクルも `x0 <- 0` として
表示される。

### 有効化方法

`Veryl.toml` に Verilator のコンパイル引数として以下を追加する:

```toml
[test.verilator]
compile_args = ["+define+CORE_TRACE"]
```

その上で `make test` または `make riscv-tests-test` を `--verbose` 付きで実行:

```sh
~/.cargo/bin/veryl test --verbose 2>&1 | grep "CORE\] pc="
```

### 使い方の例

riscv-tests の特定の失敗テストだけを対象にする場合:

1. `src/tb_riscv_isa.veryl` を編集して該当 `#[test]` ブロック以外をコメントアウト/削除
   (もしくは別ファイルに退避してから単体ブロックを残す)
2. 上記 `compile_args` を追加してビルド・実行
3. 該当テストの ELF を `riscv64-unknown-elf-objdump -d` で逆アセンブルし、
   出力された PC を突き合わせて挙動を比較

トレースで明らかになった代表例: 「同一 PC が連続 2 回コミットされる」→ パイプラインの
二重実行バグ ([porting_log.md](porting_log.md) 参照)。

## メモリ容量

`SimTop` のデフォルト `MEM_WORDS = 4096` (16 KB) に対し、riscv-tests 用には
`RiscvTestHarness #(MEM_WORDS: 16384)` (64 KB) を渡している。riscv-tests の
バイナリは `--pad-to 0x80002000` で 8 KB 化しているが、テストによっては .data 領域が
必要になるため余裕を持たせている。
