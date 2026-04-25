# riscv-veryl

Veryl による RISC-V RV32I CPU コアの実装。
元実装: `../seccamp_riscv_cpu` (Chisel)

## プロジェクト構成

```
src/          Veryl ソースファイル
target/       veryl build の生成物 (SystemVerilog) — git 管理外
doc/          設計ドキュメント・ポーティング方針
```

## ツールチェーン

- **Veryl** 0.16.4 — `veryl build` で SystemVerilog を生成
- **verilator** — シミュレーション
- パスが通っている: `~/.cargo/bin/veryl`

## よく使うコマンド

```sh
veryl fmt           # フォーマット
veryl check         # 型・構文チェック
veryl build         # SV 生成 (target/ へ出力)
veryl test          # テスト実行
```

## ポーティング対象

`../seccamp_riscv_cpu` の Chisel 実装 (RV32I 5段パイプライン) を Veryl に移植する。
詳細は `doc/` 以下を参照。

## 命名規則

Veryl の規約に従い `snake_case` を使用。
Chisel の `camelCase` 識別子は対応する `snake_case` に変換する。
