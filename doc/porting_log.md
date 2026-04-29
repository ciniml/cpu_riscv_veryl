# Veryl ポーティング作業記録

対象: `../seccamp_riscv_cpu` (Chisel RV32I 5段パイプライン) → Veryl 0.16.4  
目標: `veryl check` / `veryl build` / `veryl test` (test_add, test_branch) の全通過

---

## 作業の流れ

1. `Veryl.toml` の修正
2. `src/riscv_pkg.veryl` — enum・定数の定義
3. `src/memory.veryl` — シミュレーション用デュアルポート SRAM
4. `src/core.veryl` — 5段パイプラインコア
5. `src/sim_top.veryl` — シミュレーション用トップ
6. `src/tb_core.veryl` — `veryl test` 用テストベンチ
7. `test/add_test.hex` / `test/branch_test.hex` — テスト用バイナリ
8. `veryl check` → `veryl build` → `veryl test` のデバッグサイクル

---

## 難しかった点・ハマりポイント

### 1. Veryl 0.16.4 の `if` 式構文の変更

**現象**: `let x: logic<32> = if cond { val_a } else { val_b };` でパースエラー。

**原因**: Veryl 0.14.x では `if` 式が `if cond { ... } else { ... }` だったが、0.16.4 では
三項演算子スタイルの `if cond ? then_val : else_val` に変更された。

**対処**: すべての `if` 式を `if cond ? val : val` 形式に書き換えた。  
さらに複数条件の場合は `switch { cond1: val1, cond2: val2, default: val3 }` を使用。

```veryl
// NG (0.14.x 記法)
let fetch_inst: logic<32> = if i_imem_valid { i_imem_inst } else { BUBBLE };

// OK (0.16.4)
let fetch_inst: logic<32> = if i_imem_valid ? i_imem_inst : BUBBLE;
```

---

### 2. `let` 変数の使い方 (組み合わせ回路と `switch` 式)

**現象**: `let if_inst = if (cond) { ... }` でパースエラー。変数名 `if_inst` がキーワード `if` で始まることも混乱を招いた。

**原因と対処**:
- `let` の右辺で `if` 式が使えなかったため、`switch` 式に置き換えた
- `if` で始まる識別子名がパーサに誤解釈される可能性があったため `fetch_inst` に改名した

```veryl
// if で始まる名前を避ける
let fetch_inst: logic<32> = switch {
    i_imem_valid: i_imem_inst,
    default     : BUBBLE     ,
};
```

---

### 3. `if` 式を算術式の中で使えない

**現象**: `let x = base_val + if cond { offset } else { 0 };` でパースエラー。

**原因**: 0.16.4 では `if` 式を二項演算子のオペランドとして直接使えない。

**対処**: 中間 `let` 変数に分割した。

```veryl
// NG
let id_exc_target = (csr_trap_vector & 32'hFFFF_FFFC) + if (cond) { offset } else { 32'b0 };

// OK
let id_exc_vec_offset: logic<32> = if cond ? offset : 32'b0;
let id_exc_target: logic<32>     = (csr_trap_vector & 32'hFFFF_FFFC) + id_exc_vec_offset;
```

---

### 4. キャスト構文の制約

**現象**:
- `expr as signed logic<32>` → `Unexpected token: 'signed'`
- `expr as logic<32>` → `Unexpected token: 'logic'` (パラメータ付き型はキャスト不可)

**原因**: Veryl ではキャスト先に型修飾子付きの複合型や、型パラメータ付き型を直接使えない。

**対処**:
- 符号付きキャストは `$signed(expr)` を使う
- `logic<32>` への代入は型推論に任せてキャストを省略

```veryl
// NG
let sra_out = (exe_reg_op1_data as signed logic<32>) >>> shift;

// OK
let sra_out = $signed(exe_reg_op1_data) >>> shift;
```

---

### 5. カッコ付き式へのビットスライス

**現象**: `(complex_expr)[3:0]` → `Unexpected token: '['`

**原因**: Veryl はカッコで囲んだ式に対して直接ビットスライスを記述できない。

**対処**: 中間 `let` 変数を介してスライスする。

```veryl
// NG
let exe_mem_wstrb: logic<4> = (wstrb_base << offset)[3:0];

// OK
let exe_wstrb_base: logic<4> = ...;
let exe_mem_wstrb : logic<4> = exe_wstrb_base << exe_alu_out[1:0];
```

---

### 6. `var` の多重代入エラー (`multiple_assignment`)

**現象**: `initial { $readmemh(..., mem); }` と `always_ff { if i_dmem_wen { mem[...] = ...; } }` を両方書くと  
`multiple_assignment: mem is assigned in multiple procedural blocks` エラー。

**原因**: Veryl では `var` 信号を複数の手続きブロック (`initial`, `always_ff` など) から  
同時に駆動することを禁止している。

**対処**: `initial` ブロックを削除し、リセット時の `$readmemh` を `always_ff { if_reset { ... } }` に移動して  
1つのブロックに統合した。

```veryl
// NG: initial と always_ff の両方から mem を駆動
initial {
    $readmemh(INIT_FILE, mem);
}
always_ff {
    if i_dmem_wen { mem[dmem_waddr] = ...; }
}

// OK: if_reset の中に $readmemh を入れて1ブロックに統合
always_ff {
    if_reset {
        $readmemh(INIT_FILE, mem);
    } else {
        if i_dmem_wen { mem[dmem_waddr] = ...; }
    }
}
```

---

### 7. `var` の未代入エラー (`unassign_variable`)

**現象**: `var stall_flg: logic;` を `always_comb` で駆動すると  
`unassign_variable: stall_flg is unassigned` エラー。

**原因**: Veryl の意味解析は `var` が `always_ff` から駆動されることを前提としており、  
`always_comb` からの代入を「代入済み」と認識しない。

**対処**: 組み合わせ論理は `var` ではなく `let` で定義する。

```veryl
// NG
var stall_flg: logic;
always_comb { stall_flg = id_rs1_hz | id_rs2_hz | mem_stall_flg; }

// OK
let stall_flg: logic = id_rs1_hz | id_rs2_hz | mem_stall_flg;
```

---

### 8. 配列宣言の空白

**現象**: `var mem: logic<32>[MEM_WORDS];` でパースエラー。

**原因**: Veryl では配列の `[` の前に空白が必要。

**対処**: `var mem: logic<32> [MEM_WORDS];`

---

### 9. リセット極性の不一致 (`reset_async_low` vs `reset_sync_high`)

**現象**: `veryl check` / `veryl build` は通るが、シミュレーションでテストが TIMEOUT または FAIL。

**原因**: Veryl の `input reset` はデフォルトで **非同期アクティブ Low** (`reset_async_low`) に対応する  
SystemVerilog を生成する:

```sv
// Veryl `input reset` の生成コード
always_ff @ (posedge i_clk, negedge i_rst) begin
    if (!i_rst) begin  // rst=0 でリセット
```

一方、テストベンチは**同期アクティブ High** の慣例 (`rst=1` でリセット、`rst=0` で通常動作) を採用している。  
この不一致により、テストベンチが `rst=0` に戻した瞬間にリセットが掛かり続け、  
CPU が正常に動作しなかった。

**対処**: 全モジュールのリセット型を `reset_sync_high` に変更した。

```veryl
// NG
i_rst: input reset,

// OK: アクティブ High 同期リセット
i_rst: input reset_sync_high,
```

生成される SystemVerilog:
```sv
// reset_sync_high → 同期アクティブ High
always_ff @ (posedge i_clk) begin
    if (i_rst) begin  // rst=1 でリセット
```

---

### 10. `veryl test` の作業ディレクトリと `$readmemh` パス

**現象**: `veryl build` は成功するが、`veryl test` 実行時に  
`$readmemh: file not found` または `TIMEOUT`。

**原因**: `veryl test` はシミュレーションを `/tmp/.tmpXXXXXX/obj_dir/` で実行するため、  
テストベンチ中の相対パス (`"test/add_test.hex"`) が解決できない。

**対処**: テストベンチ内のパスを絶対パスに変更した。

```sv
// NG
INIT_FILE("/home/.../riscv-veryl/test/add_test.hex"  // 相対パスは NG
// OK
INIT_FILE("/home/kenta/repos/riscv-veryl/test/add_test.hex")  // 絶対パス
```

---

### 11. テストベンチ用 hex ファイルの分岐オフセット誤り

**現象**: `test_branch` が FAIL (`exit without success`)。  
`test_add` は PASS していたため、CPU 本体ではなくテストプログラムの問題と特定。

**原因**: `branch_test.hex` の BEQ 命令のオフセットが誤っていた。

```
0x80000008: beq x1, x2, +8   (00208463) ← 誤: PC+8 = 0x80000010 (fail ecall)
```

BEQ で「fail 用 addi x10=1」と「fail 用 ecall」の **2命令 (8バイト)** を飛び越えるには  
オフセット +12 が必要。+8 だと fail ecall にジャンプしてしまい、  
その時点では success_reg が立っていないため FAIL。

**対処**: BEQ 命令を `00208463` (+8) から `00208663` (+12) に修正した。

```
# 修正前: beq x1, x2, +8  → 0x80000010 (fail ecall) に飛ぶ
00208463

# 修正後: beq x1, x2, +12 → 0x80000014 (addi x10,x0,0 = success marker) に飛ぶ
00208663
```

---

## 最終結果 (Phase 1)

```
veryl check  → OK (警告なし)
veryl build  → OK (SystemVerilog 生成)
veryl test   → 2 passed, 0 failed
               [test_add]    PASS
               [test_branch] PASS
```

---

# Phase 2: riscv-tests 取り込みで発覚した CPU バグ

riscv-tests の rv32ui-p-* 38 件を取り込んだ結果、当初 23/38 PASS / 15/38 FAIL。
原因を切り分けるため [src/core.veryl](../src/core.veryl) に `+define+CORE_TRACE` でゲートされる
リタイア命令トレース (PC + writeback) を仕込み、失敗テストを 1 つずつ追跡。
最終的に**コア実装の 2 件のバグ**を修正することで全 38 件 PASS となった。

詳細は [riscv_tests_integration.md](riscv_tests_integration.md) 参照。

## バグ #1: パイプラインの二重実行

**現象**: `lui` テストの test_3 が pass しているように見えるが、その後 RVTEST_FAIL の中で
`gp` が `gp << 1` を**2 回**かけられた値となり、`tohost` に書く失敗コードが
`(gp << 2) | 1` になってしまう。最終的な fail code が `(6<<1)|1 = 0xd` のように
本来の `(testnum<<1)|1` から 1 ビットずれる。

トレース (twice committed):
```
pc=800001c4 x3 <- 0x6   ← sll gp, gp, 1   (gp=3 → 6)
pc=800001c4 x3 <- 0xc   ← sll が再実行され gp=6 → 12 になる
pc=800001c8 x3 <- 0xd   ← or gp, gp, 1 → 0xc | 1 = 0xd
```

**原因**: 命令メモリの 1 サイクルレイテンシによる `i_imem_valid=0` のストールサイクルで
IF/ID レジスタの命令を**保持**していた:

```veryl
// 修正前 — !valid 時に id_reg_inst を保持
} else if stall_flg || !i_imem_valid {
    id_reg_pc   = id_reg_pc;
    id_reg_inst = id_reg_inst;   // ← !valid で hold すると…
```

このとき `stall_flg=0` で `id_inst = id_reg_inst` (BUBBLE 化されない) のため、
EX ステージは同じ命令を**連続 2 サイクル**ラッチし、命令が 2 回実行される。
ALU 系の冪等な命令では結果は同じだが、`sll`, `add` のように rs1 を rd と兼ねる命令や
forwarding 経由でリーフを参照する命令は副作用が累積する。

**対処**: Chisel 原実装と同じセマンティクスに揃え、`!valid` 時は `id_reg_inst ← fetch_inst`
(`fetch_inst` は `i_imem_valid=0` のとき自動的に `BUBBLE`) を書き込む。

```veryl
// 修正後 — stall_flg のみ hold、!valid では BUBBLE で上書き
if exe_br_flg || exe_jmp_flg {
    id_reg_inst = BUBBLE;
} else if stall_flg {
    id_reg_inst = id_reg_inst;   // データハザードのみ hold
} else {
    id_reg_inst = fetch_inst;    // !valid のときは BUBBLE
}
```

PC レジスタ (`id_reg_pc`) は `!valid` でも保持し続ける必要がある (BUBBLE が抜けた後の
正しい命令の PC を再取得するため)。

## バグ #2: `srai` / `sra` が論理シフトに格落ち

**現象**: `srai 0xFFFFF000, 1` の結果が `0x7FFFF800` (論理シフト) になっていた。
正しくは `0xFFFFF800` (算術シフト、符号ビットを保持)。

**原因**: SystemVerilog の符号付き / 符号なし伝播ルール。Veryl の case 式が
SV の三項演算子チェーンに展開されるとき、他の枝が `logic<32>` (unsigned) のため、
`>>>` の左オペランドが unsigned 文脈に格落ちする:

```sv
// 生成された SV
exe_alu_out = (
    ... (cond_ADD) ? exe_reg_op1_data + exe_reg_op2_data :       // unsigned
    ... (cond_SRA) ? $signed(exe_reg_op1_data) >>> exe_reg_op2_data[4:0] :  // ← signed のはずが…
    ... (cond_default) ? 32'b0 : ...                              // unsigned
);
```

IEEE 1800-2017 11.6.1 により「式中に unsigned オペランドが 1 つでもあれば結果は unsigned」
となるため、`$signed()` 化したオペランドが unsigned に変換され、`>>>` が論理シフト相当の
動作になる。

**対処**: SRA だけ事前に **signed 文脈で計算**して三項演算子の外で確定させる:

```veryl
// signed 型の中間 let を導入し、shift を符号付きで完了させてから unsigned ALU 出力に渡す
let exe_sra_out: signed logic<32> = $signed(exe_reg_op1_data) >>> exe_reg_op2_data[4:0];

always_comb {
    exe_alu_out = case exe_reg_exe_fun {
        ...
        ExeFun::ALU_SRA : exe_sra_out,   // 既に算術シフト済みの値を参照
        ...
    };
}
```

## 最終結果 (Phase 2)

```
veryl test → 40 passed, 0 failed
             test_add / test_branch (既存)
             rv32ui-p-{add,addi,and,andi,auipc,beq,bge,bgeu,blt,bltu,bne,
                       jal,jalr,lb,lbu,lh,lhu,lui,lw,or,ori,sb,sh,simple,
                       sll,slli,slt,slti,sltiu,sltu,sra,srai,srl,srli,sub,
                       sw,xor,xori}
```

---

# 教訓・後追い注意点

| 教訓 | 補足 |
|------|------|
| Veryl の `signed logic<N>` 型は局所的な符号付き計算で必須 | `>>>`, `<:` (signed lt) などは文脈伝播で容易に格落ちする |
| `!i_imem_valid` 等の「外部ストール」要因は IF/ID 保持より BUBBLE 化が安全 | フォワーディングが効くデータハザードのストールとは性質が異なる |
| 自家製テストハーネス (`success_reg` + ECALL 検出) では命令レベルの誤動作を検出しきれない | riscv-tests の tohost プロトコルが大量のテストパターンで網羅的に潰してくれる |
| トレース ($display) は早めに用意しておく | バグ調査では VCD よりログのほうが小回りが利く局面が多い |
