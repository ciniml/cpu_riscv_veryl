# 開発ジャーナル

## 2026-05-09: UART double-pop バグと IO ペリフェラル combinational 化

### 発覚経緯

Tang Nano 9K 上で `make user_blink-load PORT=/dev/ttyUSB1` を実行すると、
ホスト側スクリプトは bootrom から `READY\r\n` を受信できるものの、
length+payload を送信した後の `OK\r\n` が返らず、LED の回転も停止
する症状を確認した。実機デバッグだけでは内部状態を観察できないため、
`src/tb_bootloader.veryl` を新設してフルシステム (実 bootrom hex を
Memory に読み込み + UART RX/TX を SV テストベンチで駆動) で再現
することにした。これにより `veryl test` の枠内で完全に再現でき、
PC・FIFO カウンタ・レジスタ値を `$display` で観察可能になった。

### 副次バグ: `riscv_pkg::START_ADDR` の名前衝突

シミュレーション開始直後、PC が期待される `0x0000_0000` ではなく
`0x8000_0000` から始まるという挙動が見えた。原因は `src/riscv_pkg.veryl`
に `const START_ADDR: logic<32> = 32'h8000_0000` が定義されており、
`Core` モジュールの `param START_ADDR` を陰蔽していたこと。Veryl の
名前解決はモジュール内で同名識別子があった場合、package スコープの
`const` を優先する形で SV を生成していた:

```sv
// generated core.sv (修正前)
parameter logic [32-1:0] START_ADDR = 32'h8000_0000;  // 宣言だけ残る
...
if_reg_pc <= riscv_core_riscv_pkg::START_ADDR;        // const が使われる
```

FPGA では BSRAM のアドレスデコードが下位ビットだけ使うため "たまたま"
動いていたが、Verilator は範囲外アクセスを X にしてしまうため
シミュレーションが崩れていた。`riscv_pkg.veryl` から `START_ADDR`
const を削除して解消。

### 本題: UART double-pop の根本原因

bootrom は `LOAD` 検出 → `READY` 送信までは到達するが、`uart_get_u32_le`
の最初の `uart_getc` 呼び出し以降、spin loop を抜けられないことが
PC トレースで判明した。FIFO 状態を見ると、

- `pushes=16, pops=16`: ホストが送った 16 バイトすべてが RX FIFO に
  push され、すべて pop されている。
- にもかかわらず CPU から見た `uart_getc` は最初の 1 回しか
  `byte != 0` を返していない。

つまり **CPU が読み出す前に FIFO がバイトを失っていた**。

メカニズム:

1. CPU の `o_dmem_ren = (mem_reg_wb_sel == WB_MEM)` は combinational。
   ロード命令が MEM 段にいる間、`ren` は立ちっぱなし。
2. UART の旧実装は `rvalid` を `rvalid_q = i_ren` で 1 サイクル
   登録。よって CPU は cycle N で `rvalid=0` を見て `mem_stall_flg=1`
   → cycle N+1 で `rvalid_q=1` を見て stall 解除。
3. 問題はストール中も `o_dmem_ren=1` のままなこと。UART の
   `do_rx_pop = i_ren && sel_data && rx_valid` は cycle N と N+1 の
   両方で評価される。
4. ちょうど cycle N → N+1 の edge でバイトが FIFO に到着すると、
   cycle N+1 でも `rx_valid=1` となり pop が発火 → カウンタは
   1→0 に戻り、`rx_rptr` も次の場所へ。
5. しかし CPU の `mem_wb_data` に latch される `i_dmem_rdata` は
   cycle N+1 時点の `rdata_q`、すなわち cycle N (FIFO empty 時) の
   read_data がそのまま保持されたもの → CPU はジャンクを受け取り、
   ストール中に到着したバイトはサイレントに消失。

`uart_getc` の spin loop は `rx_valid=0` しか観測できなくなり、
無限ループ。これが実機で OK が返らない直接の原因。

### seccamp_riscv_cpu との比較

オリジナルの Chisel 実装 (`/home/kenta/repos/seccamp_riscv_cpu/cpu_design/src/main/scala/cpu/`) を
確認したところ、CPU 側のストール挙動は完全に同一だった:

```scala
// Core.scala:373-379
io.dmem.ren  := mem_reg_wb_sel === WB_MEM    // combinational
mem_stall_flg := io.dmem.ren && !io.dmem.rvalid
```

つまり `ren` を 2 サイクル立てる挙動は seccamp も同じ。違いは IO 側で:

- **Memory.scala** — `rvalid` をレジスタ化して 1 サイクル後の **パルス**:
  ```scala
  val rvalid = RegInit(false.B)
  io.dmem.rvalid := rvalid
  rvalid := false.B               // 毎サイクルデフォルトで 0
  when( io.dmem.ren && !io.dmem.wen && !rvalid ) {
    rvalid := true.B              // 1 サイクルだけパルス
  }
  ```
  CPU は cycle N で `rvalid=0` (stall) → cycle N+1 で `rvalid=1` (パルス)
  → cycle N+2 では `rvalid=0` (パルス終了)。Memory は read 副作用を
  持たないので `ren` が 2 サイクル立っていても問題なし。
- **IORegister.scala** — `io.mem.rvalid := inSignals(32)` で、
  consumer 側が `io.in(i).valid := true.B` を恒常的に与えているため、
  `rvalid` は IO 領域に当たれば **常に combinational に 1**。
  CPU は cycle N で即 `rvalid=1` を見るので **stall せず**、
  pipeline は edge N → N+1 で前進 → cycle N+1 で `mem_reg_wb_sel`
  が次命令の値に更新され `o_dmem_ren=0`。

すなわち seccamp は **dmem ターゲットごとに異なる latency モデル**
を使い分けていた。Memory は registered (1 サイクル stall)、IO は
combinational (stall なし)。CPU の stall ロジックは両者を等しく扱える。

我々の Veryl 実装は UART/GPIO/SysInfo すべてを Memory と同じ
「1 サイクル登録」にしてしまっていたのが double-pop の真因。

### 採用した修正

IO ペリフェラル (UART/GPIO/SysInfo) の `rvalid_q` / `rdata_q` 登録を
撤去し、`o_rvalid = 1'b1` / `o_rdata = <combinational>` に戻して
seccamp と等価な動作にする:

| ファイル | 変更 |
|---------|------|
| `src/uart.veryl` | `rvalid_q`/`rdata_q` 撤去、`do_rx_pop` から `!rvalid_q` ガードも撤去 |
| `src/gpio.veryl` | 同上 (挙動は変わらない) |
| `src/sys_info.veryl` | 同上 |
| `src/memory.veryl` | **変更なし** (BSRAM 推論のため registered のまま) |
| `src/core.veryl` | **変更なし** |
| `src/dmem_decoder.veryl` | **変更なし** |

これで `ren` は IO ロードでは構造的に 1 サイクル、Memory ロードでは
2 サイクル、と自然に分岐し、`do_rx_pop` も自動的に 1 回で済む。

### 検討して棄却した代替案

1. **`do_rx_pop &= !rvalid_q` のワークアラウンドだけで止める**
   - 当初の暫定修正。テストは通るが「CPU が `ren` を 2 サイクル立てる
     こと自体はバグである」というユーザの指摘に対して根本的な解では
     ない。CPU と IO の latency 不整合という設計上の歪みが残る。
2. **CPU 側で `o_dmem_ren` をパルス化する**
   - 一見もっとも筋が良さそうだが、seccamp の Chisel 実装と異なる
     設計になってしまう。Memory が現状の registered rvalid 1 サイクル
     latency を前提にしているのでパイプラインの再検証が必要になる
     上、得られる効果は IO 側の修正と等価。

### 検証結果

- `make test`: 45 passed / 0 failed (riscv-tests 44 件 +
  `tb_bootloader` 1 件)。
- `make rebuild` (Tang Nano 9K): bitstream 再生成成功。FF 数は
  UART/GPIO/SysInfo の `rvalid_q`+`rdata_q` ぶん約 99 個減少する
  見込み (実数は合成レポートで確認)。
- 実機 `make user_blink-load`: `OK\r\n` 受信 → user_blink バナー
  → 逆方向 LED 回転を確認。

### 残課題・追加メモ

- 同じ「read 副作用持ち IO」を将来追加する際は、必ず seccamp 流の
  combinational rvalid モデル (本変更後の UART 実装が参考形) で
  書くこと。registered にした瞬間に同じ double-pop 問題が再発する。
- ロールバック合図: `grep -n '!rvalid_q' src/uart.veryl` で何も
  出なければ、本修正以前のワークアラウンドは完全に除去されている。
