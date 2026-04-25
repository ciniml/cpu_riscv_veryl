# Veryl ポーティング方針

元実装: `../seccamp_riscv_cpu` (Chisel 3)
目標: Veryl 0.16.4 による等価な RV32I 5 段パイプライン CPU

---

## 1. ポーティング方針サマリ

| 方針 | 内容 |
|------|------|
| **1対1移植を基本とする** | Chisel の設計構造・ステージ分割をそのまま踏襲し、不要な再設計は避ける |
| **Veryl の機能を活用する** | `enum`, `struct`, `function`, `interface` で可読性を向上させる |
| **ベクタ拡張は対象外** | `VSETVLI`, `VLE`, `VSE`, `VADDVV`, `PCNT` は今回スコープ外 |
| **FPGA プリミティブは分離** | Gowin DPB 依存コードは分離し、generic メモリを先に実装する |

---

## 2. Chisel → Veryl 対応表

### 2.1 型・データ型

| Chisel | Veryl | 備考 |
|--------|-------|------|
| `UInt(N.W)` | `logic<N>` | |
| `Bool()` | `logic` | 1bit |
| `SInt(N.W)` | `signed logic<N>` | |
| `RegInit(x)` | `var reg: logic = x;` | |
| `Wire(...)` | `var wire: logic;` | combinational |
| `Mem(n, UInt(N.W))` | `var mem: logic<N>[n];` | |

### 2.2 演算

| Chisel | Veryl |
|--------|-------|
| `Cat(a, b)` | `{a, b}` |
| `Fill(n, x)` | `{n{x}}` |
| `a ## b` | `{a, b}` |
| `MuxCase(default, Seq(...))` | `always_comb` + `unique case` or priority `if` |
| `MuxLookup(key, default)(...)` | `always_comb` + `case` |
| `ListLookup(...)` | `always_comb` + `case` + 複数信号同時代入 |
| `a.asSInt` | `signed'(a)` |
| `a << b(4,0)` | `a << b[4:0]` |

### 2.3 モジュール定義

```veryl
// Chisel
class Foo extends Module {
  val io = IO(new Bundle { ... })
  ...
}

// Veryl
module Foo (
  clk: input clock,
  rst: input reset,
  ...
) {
  ...
}
```

### 2.4 Bundle / Interface

Chisel の `Bundle` は Veryl の `struct` または `interface` で表現する。
複数モジュール間で共有されるポートは `interface` を使う。

```veryl
// ImemPortIo に相当
interface imem_if {
  var addr : logic<32>;
  var inst : logic<32>;
  var valid: logic   ;

  modport master {
    addr : output,
    inst : input ,
    valid: input ,
  }
  modport slave {
    addr : input ,
    inst : output,
    valid: output,
  }
}
```

---

## 3. 実装順序

### Phase 1: 基盤
1. `src/types.veryl` — 共通定数・enum 定義
   - `ExeFun`, `Op1Sel`, `Op2Sel`, `MemWen`, `RfWen`, `WbSel`, `CsrCmd`, `MemWidth`
2. `src/interfaces.veryl` — `imem_if`, `dmem_if`
3. `src/memory.veryl` — `DualPortMemory` (generic、シミュレーション用)

### Phase 2: CPU コア
4. `src/core.veryl` — パイプライン 5 段
   - IF ステージ
   - ID ステージ (デコーダ内包)
   - EX ステージ (ALU)
   - MEM ステージ (CSR 処理含む)
   - WB ステージ
5. `src/csr.veryl` — CSR レジスタ群の struct 定義・ビット操作関数

### Phase 3: 周辺機器・システム統合
6. `src/dmem_decoder.veryl` — アドレスデコーダ
7. `src/gpio.veryl` — GPIO レジスタ
8. `src/top.veryl` — トップモジュール (Core + Memory + Decoder + GPIO)
9. `src/sim_top.veryl` — シミュレーション用トップ

### Phase 4: テスト・検証
10. `src/tb_core.veryl` — `veryl test` 用テストベンチ
11. 既存の Chisel テストと波形比較

---

## 4. Veryl 特有の注意点

### 4.1 clock/reset の扱い
Veryl はモジュールに自動で `clk`/`rst` が追加される (`clock`/`reset` 型)。
`always_ff` のセンシティビティは自動解決されるため、Chisel の `RegInit` に相当する
初期値付きレジスタは以下のように書く:

```veryl
var if_reg_pc: logic<32> = 32'h8000_0000;
always_ff {
  if_rst {
    if_reg_pc = 32'h8000_0000;
  } else if !stall_flg {
    if_reg_pc = if_pc_next;
  }
}
```

### 4.2 符号付き演算
Veryl は `signed'(x)` キャストで符号付き演算が可能。
SLT/SRA/分岐 (BLT/BGE) で使用する。

```veryl
let slt_result: logic<32> = if signed'(op1) < signed'(op2) { 32'h1 } else { 32'h0 };
```

### 4.3 enum と `case`

```veryl
enum ExeFun: logic<5> {
  ALU_X    = 5'd0,
  ALU_ADD  = 5'd1,
  ALU_SUB  = 5'd2,
  // ...
  BR_BEQ   = 5'd11,
  // ...
}
```

Chisel の `MuxCase` は Veryl では `always_comb` + `unique case` または優先付き `if-else if` で表現する。

### 4.4 メモリ

Veryl の `$memf`/`$readmemh` 相当は `veryl test` 環境では `$readmemh` が使える。
シミュレーション向けには SystemVerilog の `initial $readmemh(...)` を `unsafe` ブロックで呼び出す。

### 4.5 BUBBLE の扱い
Chisel では `0x00000013` (ADDI x0,x0,0) を BUBBLE として使用。
Veryl でも同じ定数を `const BUBBLE: logic<32> = 32'h0000_0013;` として定義する。

---

## 5. ファイル構成 (目標)

```
src/
  types.veryl          -- 定数・enum
  interfaces.veryl     -- imem_if, dmem_if
  csr_types.veryl      -- CSR 関連 struct
  memory.veryl         -- DualPortMemory
  dmem_decoder.veryl   -- DMemDecoder
  gpio.veryl           -- Gpio
  core.veryl           -- Core (5-stage pipeline)
  top.veryl            -- Top
  sim_top.veryl        -- SimTop
doc/
  chisel_analysis.md   -- 本解析ドキュメント
  porting_plan.md      -- 本ファイル
Veryl.toml
CLAUDE.md
.gitignore
```

---

## 6. 既知の差異・注意点

| 項目 | Chisel | Veryl | 対処 |
|------|--------|-------|------|
| パラメータ付きモジュール | `class Core(startAddress: UInt)` | `module Core #(param START_ADDR: logic<32> = ...)` | Veryl の `#(param ...)` 構文を使う |
| Gowin DPB プリミティブ | `GowinDualPortMemory` | SystemVerilog BlackBox | Phase 3 以降で対応 |
| `loadMemoryFromFileInline` | Chisel の init | `$readmemh` (`unsafe`) | シミュレーション用のみ実装 |
| `printf` デバッグ出力 | `printf(p"...")` | `$display(...)` (`unsafe`) | シミュレーション時のみ有効化 |
| ベクタ拡張 | `VSETVLI`, `VLE`, `VSE`, `VADDVV` | 対象外 | スコープ外 |
