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
```

クリーンアップ:

```sh
make riscv-tests-clean   # hex とテストベンチを削除
make clean               # 上記 + target/ 等も削除
```

## スキップしているテスト

`tools/build_riscv_tests.sh` の `SKIP` 変数で除外:

- `fence_i` — 本コアは FENCE.I 未実装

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

## メモリ容量

`SimTop` のデフォルト `MEM_WORDS = 4096` (16 KB) に対し、riscv-tests 用には
`RiscvTestHarness #(MEM_WORDS: 16384)` (64 KB) を渡している。riscv-tests の
バイナリは `--pad-to 0x80002000` で 8 KB 化しているが、テストによっては .data 領域が
必要になるため余裕を持たせている。
