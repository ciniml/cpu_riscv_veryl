# Veryl シミュレータ活用メモ

Veryl 0.16.4 の `veryl test` を別プロジェクトで使うときに参考にできる事項を、本リポジトリで実地に確かめた範囲でまとめる。
2026-04 時点の情報なので将来の Veryl リリースで変わる可能性がある。

---

## 1. 全体像

`veryl test` は内部的に以下を行う:

1. `Veryl.toml` の `[build]` を見て SystemVerilog を生成する (`veryl build` 相当)
2. `tempfile::tempdir()` で `/tmp/.tmpXXXXXX/` を作る
3. `[test] include_files` に列挙したファイルを **basename だけ** でその一時ディレクトリにコピーする
4. その一時ディレクトリで Verilator (デフォルト) を呼び出してコンパイル
5. 生成バイナリ `./obj_dir/simv` をその一時ディレクトリで実行
6. 終了コードと出力を集計し `Completed tests : N passed, M failed` を表示

ソース: `crates/veryl/src/runner/verilator.rs`

```rust
let temp_dir = tempfile::tempdir()?;
for include_file in &metadata.test.include_files {
    let target_path = temp_dir.path().join(file_name);  // ← basename のみ
    std::fs::copy(include_file, &target_path);
}
new_cmd("verilator")
    .args(&opt)
    .arg("-f").arg(metadata.filelist_path())
    .arg("-o").arg("simv")
    .args(&defines)
    .args(&metadata.test.verilator.compile_args)
    .current_dir(temp_dir.path())
    ...
Command::new("./obj_dir/simv")
    .args(&metadata.test.verilator.simulate_args)
    .current_dir(temp_dir.path())
```

これを踏まえると重要な性質が見えてくる:

- `$readmemh` などで参照するファイルは **basename だけで参照する**。フルパスは temp_dir 経由では機能しない (絶対パスでホスト直指定する手もあるが移植性なし)
- カレントディレクトリは temp_dir なので、シミュレーション中に作るファイル (波形、ログ) も終了時に消える。残したいなら絶対パスを plusarg で渡す
- 生成 SV (`target/*.sv`) と filelist (`*.f`) はホスト側に残るので、後から参照できる

---

## 2. `Veryl.toml` の重要セクション

```toml
[project]
name    = "my_proj"
version = "0.1.0"

[build]
sources = ["src"]
target  = { type = "directory", path = "target" }

[test]
# Verilator が起動する一時ディレクトリにコピーされる外部ファイル
include_files = [
    "test/data/program.hex",
]

[test.verilator]
# verilator コマンドに足す引数 (`+define+...`, `-Wno-XXX` など)
compile_args  = ["+define+MY_FLAG", "-Wno-PINMISSING"]
# シミュレーションバイナリ (./obj_dir/simv) に足す引数 (plusargs 等)
simulate_args = ["+log_path=/tmp/run.log"]
```

### `[test]` のデフォルト

- `simulator = "verilator"` がデフォルト。`vcs`, `dsim`, `vivado` も選べるが
  Verilator 以外は手元で未検証
- `waveform_format = "vcd"` (`fst` も選べる)
- `waveform_target` は `target` (テストごとにディレクトリが切られる) または
  `directory { path = "..." }`

---

## 3. テストベンチの書き方

Veryl 自体のテスト宣言は `#[test(name)]` 属性 + `embed (inline) sv {{{ ... }}}` ブロック。

```veryl
// 形だけのモジュール (Veryl の構文要件)
module TbExample {}

#[test(my_test_a)]
embed (inline) sv{{{
module my_test_a;
    logic clk;
    logic rst;
    initial clk = 0;
    always #5 clk = ~clk;

    riscv_core_SimTop dut (.i_clk(clk), .i_rst(rst), ...);

    initial begin
        rst = 1;
        repeat(5) @(posedge clk);
        rst = 0;
        // ... do test ...
        if (passed) $finish;
        else $fatal(1, "[my_test_a] FAIL: ...");
    end
endmodule
}}}
```

### 命名規則

- `riscv_core` (= プロジェクト名) が Veryl が SV へ出力するモジュールに自動プリフィックス
  される。例: Veryl で `module SimTop` → SV では `riscv_core_SimTop`
- 一方で `embed (inline) sv` 内に書いた `module my_test_a` はそのまま `my_test_a`
  という SV モジュール名になる
- これらの名前衝突を避けるため、テスト名はプロジェクト・モジュール名と被らせない

### テスト合否判定

- `$finish` で正常終了 → PASS
- `$fatal(severity, "...")` で異常終了 → FAIL
- 出力に `%Error: ... Verilog $stop` があると FAIL 扱い
- タイムアウト機構は標準では無いので、テストベンチ側でサイクルカウンタ +
  `$fatal` を仕込む

---

## 4. include_files の罠と回避

Verilator runner のコードはこうなっている:

```rust
let target_path = temp_dir.path().join(file_name);
std::fs::copy(include_file, &target_path);
```

`file_name` は `include_file.iter().next_back()` — つまり**パスの最後の要素 (basename)
だけ**が使われる。これは:

- ✅ 良い: テストベンチ内では `$readmemh("program.hex", mem)` のように相対パスで参照できる
- ⚠️ 注意: 異なるディレクトリの同名ファイルを並行して include すると後勝ちで上書きされる
  (例: `test/data/foo.hex` と `test/other/foo.hex` を両方 include すると片方が消える)
- ⚠️ 注意: ディレクトリは include できない (`Including directories currently unsupported`
  と早期にエラーになる)

回避策:

- 同名衝突時は事前に bin に詰めるかディレクトリ構成を変える
- 動的にテストごとに違うファイルを使うときは、`$value$plusargs` でプログラムから
  ファイル名を受け取る方法もある

---

## 5. リセット型と polarity

Veryl の `input reset` は **`reset_async_low`** (非同期 active-low) を生成する:

```sv
always_ff @ (posedge i_clk, negedge i_rst) begin
    if (!i_rst) begin  // リセット時
```

しかし慣習的なテストベンチは active-high (`rst = 1` でリセット) を書くことが多い。
そのギャップで「`veryl build` は通るが `veryl test` で TIMEOUT」という症状になる。

明示的に書き分けると安全:

| Veryl 宣言 | 生成 SV |
|---------|---------|
| `input reset` | `posedge clk, negedge rst` + `if (!rst)` (async low) |
| `input reset_async_low` | 同上 |
| `input reset_async_high` | `posedge clk, posedge rst` + `if (rst)` |
| `input reset_sync_low` | `posedge clk` + `if (!rst)` (sync low) |
| `input reset_sync_high` | `posedge clk` + `if (rst)` (sync high) |

testbench で `rst = 1; #5; rst = 0;` のような書き方をするなら
**`reset_sync_high`** が一番素直。

---

## 6. リセット中の `$readmemh`

メモリ初期化を `$readmemh` で行う場合、Veryl 0.16.4 では `initial` ブロックを使うと
`always_ff` での書き込みと衝突して `multiple_assignment` エラーになる。  
解決策は `$readmemh` を `if_reset` の中で呼ぶこと:

```veryl
always_ff {
    if_reset {
        $readmemh(INIT_FILE, mem);   // ← OK
    } else {
        if i_dmem_wen {
            mem[addr] = wdata;
        }
    }
}
```

`reset_sync_high` で書けば、`i_rst=1` の間 `$readmemh` が毎クロックエッジで呼ばれ続けるが
中身は冪等なので問題ない。

---

## 7. 波形ダンプ

`veryl test --wave` を付けると Verilator に `--trace` (VCD) または `--trace-fst` が渡る。
さらにテストベンチ内で `__veryl_wavedump_<project>_<test>__` という define が立つので、
それを見て `$dumpfile` / `$dumpvars` を仕込めば良い。

```sv
`ifdef __veryl_wavedump_riscv_core_test_add__
initial begin
    $dumpfile("test_add.vcd");
    $dumpvars(0, test_add);
end
`endif
```

`waveform_target` が `target` (デフォルト) のとき、生成された VCD は実行後に
`target/<test_name>.vcd` (または `<test_name>.fst`) にコピーされる。

---

## 8. `+define+` と plusargs

### コンパイル時マクロ

`Veryl.toml` の `compile_args` に `+define+FOO` を追加すると Verilator にそのまま渡る。
SV 側では `` `ifdef FOO `` で参照できる。

```toml
[test.verilator]
compile_args = ["+define+CORE_TRACE", "+define+ANOTHER_FLAG"]
```

### 実行時 plusargs

`simulate_args` に `+key=value` を入れると `./obj_dir/simv` の起動引数になる。
SV 側では `$value$plusargs("key=%s", str_var)` または `$test$plusargs("key")` で取れる。

```toml
[test.verilator]
simulate_args = ["+log_path=/tmp/foo.log"]
```

```sv
string path;
if (!$value$plusargs("log_path=%s", path))
    path = "default.log";
```

---

## 9. テストごとに別ファイルを書く `%m` トリック

`veryl test` は同じシミュレータバイナリで複数の `#[test]` を順次実行する。各テストは
それぞれ独立した `module xxx_test;` だが、`+plusarg=` の値は全インスタンス共通。

そのため `$fopen("/tmp/out.log", "w")` を素朴に書くと、最後に走ったテストが上書きする。
Verilog の `%m` (hierarchical scope name) を使って一意化できる:

```sv
string path_template, path;
if (!$value$plusargs("log=%s", path_template))
    path_template = "trace.log";
// path_template = "/tmp/out.log" → "/tmp/out.TOP.test_a.dut.core.log"
path = $sformatf("%s.%m.log", path_template);
fp = $fopen(path, "w");
```

`%m` は `$sformatf` の中で **書き込み元のスコープ** に展開される。`embed sv` ブロック
が Veryl モジュールの内側にあるなら、その内側のフルパスになる。

---

## 10. Verilator が emit する警告でビルドが落ちる

Veryl 0.16.4 の runner は Verilator に `--assert --binary -Wno-MULTITOP` を渡すが、
他の警告 (`PINMISSING`, `WIDTHEXPAND`) は警告レベルでもエラー扱いになる。

回避策: `[test.verilator] compile_args = ["-Wno-PINMISSING"]` などをケースバイケースで
追加。テストベンチで意図的にポートを未接続にする (`.foo()`) 場合や、テスト用ハーネスで
不要なポートを `_` で潰す場合に必要になることがある。

---

## 11. 単体テスト実行 (絞り込み)

`veryl test` には `--filter` 等のテスト絞り込みフラグが**ない** (2026-04 時点)。  
特定のテストだけ走らせたい場合は:

- ソースコード (`src/tb_*.veryl`) 自体を編集して `#[test]` ブロックを減らす
- `Veryl.toml` の `[build] sources` で対象ファイルを切り替える
- 自動生成されるテストベンチなら、生成スクリプトに `--only` フィルタを実装する

本リポジトリでは `tools/gen_tb_riscv_isa.py --only <substr>` で
`src/tb_riscv_isa.veryl` を絞って再生成し、その後 `veryl test` を呼ぶ
([Makefile](../Makefile) の `riscv-tests-one` ターゲット)。

---

## 12. Verilator のトレース機能 (`--trace`)

Veryl 経由ではなく Verilator に直接渡したい場合:

```toml
[test.verilator]
compile_args = ["--trace", "--trace-structs"]
```

ただし `veryl test --wave` の方が標準的。両方を組み合わせると trace が二重になることが
あるので注意。

---

## 13. `veryl build` だけ単体で使う / 生成 SV を自作テストハーネスで使う

`veryl build` は `target/*.sv` と filelist `<project>.f` を出力する。これを別の
シミュレータ (Icarus, VCS, ModelSim) に直接食わせれば `veryl test` 抜きでも回せる:

```sh
veryl build
verilator --binary -f riscv_core.f mytest.sv
./obj_dir/simv
```

CI 用途で Verilator のバージョン固定や追加フラグが必要な場合はこのほうが扱いやすい。

---

## 14. 既知の制約・注意点

| 項目 | 内容 |
|------|------|
| `if` 式構文 | 0.14.x の `if cond { a } else { b }` は 0.16.4 で削除。三項演算子 `if cond ? a : b` または `switch { cond1: a, default: b }` を使う |
| 算術右シフト `>>>` | unsigned 文脈に格落ちする。中間 `let foo: signed logic<N> = $signed(x) >>> n;` を挟む |
| `var` の多重代入 | `initial` と `always_ff` から同じ `var` を駆動すると `multiple_assignment` エラー |
| `var` を `always_comb` で書くと | `unassign_variable` 警告。組合せ論理は `let` を使う |
| 配列 `logic<N>[K]` | `[` の前に空白が必要 (`logic<N> [K]`) |
| キャスト | `expr as signed logic<N>` は不可。`$signed(expr)` を使う |
| `if` 式を二項演算のオペランドに | 不可。中間 `let` に分ける |
| 識別子名 | `if_inst` のように予約語で始まる名前はパース失敗の元 |
| **Veryl 0.19+ forward reference 検査** | `let` の参照は**ソース順**で定義より後にしか書けない (`referring_before_definition` エラー)。`always_ff` から参照する `let` も同モジュール内で先に置く必要がある。`var` (state register) の方は宣言位置に関わらず `always_ff` から書ける |

---

## 15. テストハーネスの作り方 (推奨パターン)

DUT を直接 testbench から叩くのではなく、Veryl の `module` で**テスト用ハーネス**を組み、
`#[test]` ブロックは「クロック生成 + リセット + done 待ち」だけにすると、テスト数が増えても
同じパターンを使い回せる。

```veryl
// Veryl 側のハーネス: パラメータで挙動を切り替えられる
module MyTestHarness #(
    param INIT_FILE: string = "",
    param TIMEOUT: u32 = 10000,
) (
    i_clk: input clock,
    i_rst: input reset_sync_high,
    o_done: output logic,
    o_pass: output logic,
) {
    // ... DUT instantiate, monitor signals, latch results ...
}
```

```veryl
// 各テスト: ハーネスをパラメータ違いで叩く
#[test(my_case_a)]
embed (inline) sv{{{
module my_case_a;
    logic clk, rst, done, pass;
    initial clk = 0;
    always #5 clk = ~clk;

    riscv_core_MyTestHarness #(.INIT_FILE("a.hex")) dut (
        .i_clk(clk), .i_rst(rst),
        .o_done(done), .o_pass(pass)
    );

    initial begin
        rst = 1;
        repeat(5) @(posedge clk);
        rst = 0;
        wait(done);
        if (pass) $finish;
        else $fatal(1, "FAIL");
    end
endmodule
}}}
```

ハーネスは Veryl 側で書けるので合成可能な型・パラメータ・ステートマシンが使える。

---

## 16. ドキュメントが薄い箇所 / 自分で確認すべき点

- 各 simulator type (vcs, dsim, vivado) の詳細挙動
- `[test] include_files` でディレクトリツリーを保ちたい場合のワークアラウンド
- `veryl test` のキャッシュ (rebuild 判定の粒度)
- `--quiet` / `--verbose` の出力差
- 並列テスト実行の有無 (現状は逐次に見える)
- Veryl のテスト機能で `$assertion` を使うとどう扱われるか

これらは Veryl のソース (`crates/metadata/src/test.rs` と `crates/veryl/src/runner/`)
を読むのが一番早い。

---

## 17. 参考になる Veryl 内部ソース

- [`crates/metadata/src/test.rs`](https://github.com/veryl-lang/veryl) — `[test]` セクションの構造体定義
- [`crates/veryl/src/runner/verilator.rs`](https://github.com/veryl-lang/veryl) — Verilator runner
- 本リポジトリでも `/home/kenta/repos/veryl/` にチェックアウトしている

別プロジェクトに移植する際はこれらを直接読むと挙動の確認が早い。
