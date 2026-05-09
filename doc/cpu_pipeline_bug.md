# CPU パイプラインバグ調査メモ

`eda/cpu_riscv_veryl/src/sw/user_reversi.c` のデバッグ過程で、特定の命令パターンを実機 (Tang Nano 9K) で実行すると CPU がハング、もしくは値破壊 (s レジスタが上書きされる) を起こす現象を確認した。Verilator シミュレーションでは未確認 (本ファイルでは実機のみで検証)。

## 症状

- "alive 12345" まで UART 出力されたあと、`uart_putc` が同じ値で大量に呼ばれ続ける (画面に同一の高位バイトが永遠に出続ける)
- LED ローテーションも止まる (= for ループが進まない)
- `redraw_board()` の中の `draw_cell_at()` 呼び出しから戻ってこない、もしくは `s1` レジスタ (=ループ変数 r) が壊れて outer loop が無限ループに見える
- 失敗パターンの最終出力は `|�/0|�/0|�/0|...` (低 nibble が高位バイト 0x80+ になる) — `r` が `'0' + r` で `0x30` 台でなく `0x80+` になっている

## 最小再現

リポジトリ HEAD の `user_reversi.c`。ただし `vram_put` の `__attribute__((always_inline))` を外すと再現する。

実機転送:
```sh
cd eda/cpu_riscv_veryl
make user_reversi
make user_reversi-load PORT=/dev/ttyUSB1
```

## バイセクションで分かったこと

`redraw_board` から呼ばれる `draw_cell_at` の挙動を段階的に削って試した:

| draw_cell_at の中身 | 動作 |
|---------------------|------|
| 空 `{}` | 動く |
| `vram_put` 直接 1 回 | 動く |
| `vram_put` 直接 64 回 (redraw_board の inner loop に展開) | 動く |
| `draw_cell_at` 内に `vram_put` 2 回 (1 jal + 1 末尾 j) | 動く |
| `draw_cell_at` 内に `vram_put` 3 回 (2 jal + 1 末尾 j、分岐なし) | 動く |
| `draw_cell_at` 内に `if (cursor)` 分岐 + 各分岐で `vram_put` 3 回 (cursor=0 ハードコード、GCC が constprop で分岐除去) | 動く |
| `if (cursor)` 分岐を保ったまま、各分岐で `vram_put` 3 回 (cursor を runtime で渡し、両分岐の asm が残る) | **失敗** |
| 同上 + asm volatile barrier で末尾呼び出し最適化を防いで `ret` で終わるようにする | **失敗** |
| `vram_put` を `always_inline` 化して `draw_cell_at` の中に展開 | 動く ← 現状の対症療法 |

回避策: `vram_put` を `static inline __attribute__((always_inline))` で強制インライン化。`user_reversi.c` 内ではこれで回避できているが、関数呼び出し主体の他のコード (たとえば `bootrom`) がなぜ無事に動いているかは不明。

## 失敗する asm パターン

GCC が `draw_cell_at` を以下のように展開すると壊れる (`-Os -march=rv32i`):

```
00000258 <draw_cell_at>:
 258:   addi    sp,sp,-32
 25c:   sw      s0,24(sp)
 260:   sw      s1,20(sp)
 264:   sw      s2,16(sp)
 26c:   sw      s3,12(sp)
 274:   sw      ra,28(sp)
 278:   sw      s4,8(sp)
 ...
 290:   beqz    a4,2ec        ← cursor 分岐
 ...
 2c8:   jal     ra,40 <vram_put>     ← 最後の vram_put
 2cc:   lw      ra,28(sp)            ← ★ ここから 6 連続 lw
 2d0:   lw      s0,24(sp)
 2d4:   lw      s1,20(sp)
 2d8:   lw      s2,16(sp)
 2dc:   lw      s3,12(sp)
 2e0:   lw      s4,8(sp)
 2e4:   addi    sp,sp,32
 2e8:   ret                          ← jalr x0, 0(ra)
```

`vram_put` 自体は単純 (`slli`/`or`/`lui`/`add`/`sb`/`add`/`sb`/`ret` の計 9 命令、フレームなし)。

呼び出し元 `redraw_board` のループ:
```
 550:   ... 引数セット ...
 568:   jal     ra,25c <draw_cell_at>   ← ra = 0x56c
 56c:   bne     s0,s2,...               ← inner loop check
 ...
 57c:   jal     ra,2c <uart_putc>       ← row checkpoint
 580:   bne     s1,s0,...               ← outer loop check
```

`s1` (=outer loop counter `r`) が `draw_cell_at` を跨いで保存されるはずだが、上記パターンを通ると壊れて (大きな値になって) outer loop の終了条件 `s1 == 8` を満たさず無限ループに陥る (推定)。

UART 出力で `'0' + s1 (& 0xF)` を見ると常に同じ非印字バイトになる → `s1` が一定の壊れた値を保持し続けている (= 増加しない or 同一値で書き戻される) と読める。

## 動く asm パターン (参考)

`vram_put` を `always_inline` で展開するとフレームと退避が小さくなり、6 連続 lw → ret パターンが消える:

```
 ... uart_putc 呼び出し終わり ...
 lw   s0,8(sp)
 lw   ra,12(sp)
 addi a1,s1,5            ← 非 lw 命令が挿入される
 lw   s1,4(sp)
 li   a3,39
 li   a2,32
 addi sp,sp,16
 j    44 <vram_put>      ← 末尾呼び出し (こちらは動く)
```

連続 lw が 3 個までなら問題ない。間に他命令を挟めば問題ない。

## 推定原因 (要検証)

- `core.veryl` の RV32I 5 段パイプライン (IF/ID/EX/MEM/WB) のフォワーディングまたはストール処理で、**`jal` 直後に `lw ra` が来るパターン**、あるいは **連続する複数の `lw` が tail-call のジャンプ前にあるパターン** で何かを取りこぼしている可能性
- 具体的に怪しい点:
  - `lw ra, 28(sp)` の直前にある `jal ra, vram_put` (ra を書く命令) と、`lw ra` の干渉
  - 連続 6 つの `lw` (sp+28, sp+24, sp+20, sp+16, sp+12, sp+8) が in-flight 状態で `addi sp` → `ret` が続く時のメモリ順序
  - `Memory` モジュールの読み出しレイテンシ (rvalid タイミング) と `mem_stall_flg` 周りのタイミング
- フォワーディングロジック (`core.veryl:380-382` 付近):
  ```
  (id_rs1_addr == mem_reg_wb_addr) && (mem_reg_rf_wen == RfWen::REN_S): mem_wb_data,
  (id_rs1_addr == wb_reg_wb_addr ) && (wb_reg_rf_wen  == RfWen::REN_S): wb_reg_wb_data,
  ```
  LW が MEM ステージにいるとき、`mem_wb_data` は本当にロード済みのデータを指しているか? 連続する LW では mem_reg_wb_addr が次々書き換わるが、forwarding source としてのデータは正しいか?

## 調査の取っ掛かり

1. `user_reversi.c` の `vram_put` から `always_inline` を外して再ビルド → 失敗バイナリが手に入る
   ```c
   static void vram_put(uint32_t row, uint32_t col, char c, uint8_t attr) { ... }
   ```
   ビルド後 `cd src/sw && make user_reversi.dump` で `draw_cell_at` の epilogue が「6 連続 lw + addi sp + ret」になっていることを確認
2. Verilator で同等のパターンを実行する小さなテストケースを書いて、シミュレータで再現するか確認する。再現すれば波形が見える
3. 再現しない場合: 実機の Memory BSRAM のレイテンシがシミュレーションと違う、もしくは config 直後の状態 (mtvec/mstatus 等) がシミュレーションと違う可能性
4. core.veryl の WB-stage forwarding と MEM-stage forwarding の rs1/rs2 一致判定を見直す。特に `wb_reg_rf_wen` が LW でも正しくセットされているかを確認

## 関連ファイル

- ハング再現コード: `eda/cpu_riscv_veryl/src/sw/user_reversi.c`
- 当該 CPU 実装: `src/core.veryl` (5-stage RV32I + Zicsr)
- メモリ実装: `src/memory.veryl` (BSRAM、1 サイクルレイテンシ?)
- アドレスデコーダ: `src/dmem_decoder.veryl`
- (このセッションでの user_reversi の現状の対症療法は `vram_put` の `always_inline` 強制)
