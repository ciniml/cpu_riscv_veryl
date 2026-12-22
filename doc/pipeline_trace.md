# パイプライントレース (CPU トレースへの追加)

既存の CPU トレース (doc/cpu_trace.md、RVT 形式 → EasyCDR → 25K ビューア) に、
パイプラインの状態を足す。目的は「命令が何サイクルどこで止まったか」を実機で
取り、Konata のパイプライン図と CPI の内訳 (停止理由別) を出すこと。

## 1. 方式

コアは順序通りの単一発行 5 段 (IF / ID / EX / MEM / WB、MEM が唯一のコミット点) で、
停止は「ある段が止まると、それより古い側ではなく若い側の段がすべて止まる」形をとる
(`src/core.veryl` の段レジスタ更新条件):

| 状況 | IF/ID | ID/EX | EX/MEM |
|---|---|---|---|
| MEM 待ち (`mem_stall_flg`) | 保持 | 保持 | 保持 |
| 除算中 (`exe_busy`) | 保持 | 保持 | 空き (EXBUSY) |
| EX の結果を ID が使う (`id_rs*_hz`、EX→ID のフォワードなし) | 保持 | 空き (RAW) | 前進 |
| 分岐成立 / ジャンプ (EX で確定、予測器なし) | 空き (BRANCH) | 空き (BRANCH) | 前進 |
| トラップ / xRET / fence のコミット (`mem_flush`) | 空き | 空き | 空き (REDIRECT) |
| フェッチが来ない | 空き (FETCH / STRADDLE) | — | — |

このため、**MEM 段が毎サイクル何をしていたか (リタイア / 保持 / 空きとその理由)** だけを
記録すれば、既存のリタイア列と合わせて各命令が ID・EX・MEM に入ったサイクルを
逆算できる。全段のスナップショットや PC は要らない。

### 停止理由 (`riscv_pkg::PIPE_*`、3 bit)

| 値 | 名前 | 意味 |
|---|---|---|
| 0 | FETCH | IF が何も渡さなかった (I-cache ミス、ITLB ウォーク) |
| 1 | STRADDLE | 語境界をまたぐ 32 bit 命令の 2 回目のフェッチ |
| 2 | RAW | ID が EX の命令の結果を待った |
| 3 | BRANCH | 成立した分岐 / ジャンプで捨てた |
| 4 | REDIRECT | トラップ / MRET / SRET / SFENCE.VMA / satp 書込 / FENCE.I のコミットで捨てた |
| 5 | LOAD | MEM が読出データを待った (D-cache、DDR3、MMIO、PTW、AMO の読出相) |
| 6 | STORE | MEM が書込の受付を待った |
| 7 | EXBUSY | EX が除算中 |

LOAD / STORE は MEM に命令が居座っている状態、他は空き (バブル) で、空きは
作られた段で理由を付け (`id_reg_why` / `exe_reg_why` / `mem_reg_why`)、そのまま
下流へ流す。`Core.o_trace.why` は、リタイアしなかったサイクルの MEM の理由
(WB 段で登録して出すので `o_trace` の他のフィールドと同じ 1 サイクル遅れ)。

### 復元 (`tools/pipe_recon.py`)

1. MEM のトークン列: 命令は最初の LOAD/STORE (保持) サイクルかリタイアのサイクル
   から始まりリタイアで終わる。空きは 1 サイクル 1 トークン。
2. EX のトークン列 = MEM のトークン列から EXBUSY を除いたもの (EXBUSY は EX が
   保持している間に MEM の入口で作られる)。トークンは、1 つ前の EX トークンが
   MEM に入ったサイクルに EX に入る。
3. ID のトークン列 = EX のトークン列から RAW を除いたもの。同様に、1 つ前の
   ID トークンが EX に入ったサイクルに ID に入る。

捨てられた命令 (分岐・トラップの後ろ) は、BRANCH / REDIRECT のトークンとして
同じ位置に現れる (PC は出さない)。

## 2. RVT への載せ方 (区切り 2、`RvtEncoder` の `PIPE = 1`)

### STALL パケット

| 先頭バイト | 後続 | 意味 |
|---|---|---|
| `0 RRR NNN 1` | NNN = 7 のとき長さ 1 B | 次の INST / TRAP の前に、MEM が理由 RRR で何もリタイアしなかったサイクルが NNN + 1 (NNN = 7 なら 8 + 長さバイト、最大 263) 続いた |

INST は `0 L CCC W 00` なので下位ビットで区別できる (`0 xxxxx 10` は予約)。

- 1 リタイアのエントリ = `[SYNC か JUMP][STALL][INST / TRAP …]`。SYNC は K コードなので
  先頭のまま。STALL は「次のリタイアまでのサイクル」で、SYNC / JUMP はサイクルを持たない。
- リタイアしないサイクルで理由が変わるか連続数が 263 に達すると、溜まった連続を 1 エントリ
  (1〜2 B) で送る (同期前は送らない)。そのエントリが FIFO に入らなければ通常の取りこぼしと
  同じく次のリタイアで SYNC (lost = 1)。
- TIME は連続が溜まっていないサイクルにだけ出す。TIME のサイクル数 = それより前に
  ストリームで数えた全サイクルの次のサイクル番号。モードバイトの bit 1 = PIPE。
  デコーダは TIME 間のサイクル数の差と STALL + リタイアの合計を突き合わせる。
- エントリは 14 B (FIFO 幅 101 → 117 bit)。

### 帯域

リンク 742.5 Mbps (8b10b、コンマ 1/16) = 69.6 MB/s、20K の CPU は 27 MHz なので
1 サイクルあたり 2.58 B。連続リタイアには 0 B、最悪 (リタイアと停止が交互) でも 1 B/サイクル。
帯域の主な消費は毎命令の命令語 (`i_word=1`、3〜4 B/命令) で、効くのは命令語辞書。

### ビルドとツール

```sh
make -C eda/cpu_riscv_ddr3 rebuild TRACE_PIPE=1    # 20K (既定はオフ: 今の 25K ビューアは STALL を知らない)
tools/run_rvt_pipe_check.sh rv32mi                 # シミュレーション: RVT(PIPE) を復号し .pipe / コミットログ / TIME と照合
python3 tools/rvt_decode.py CAPTURE --resync --cpi --kanata out.kanata   # 実機キャプチャ → 理由別サイクル + Konata
```

`rvt_decode.py --kanata` は STALL から各命令の D / X / M / W を復元して Kanata ログを書く
(ラベルに PC・命令語・分類、MEM で待ったサイクル数)。シミュレーションではコア自身の
Kanata ログと 1 サイクルの定数ずれ (エンコーダが数えるリセット直後の 1 サイクル) を除いて一致。

## 3. 状態

| 区切り | 内容 | 状態 |
|---|---|---|
| 1 | コアの理由タグ + シミュレーションで Kanata と照合 | **済** (下記) |
| 2 | エンコーダの STALL、20K ビルド、生キャプチャ → PC で Konata | シミュレーション済、実機未 |
| 3 | 25K デコーダ / カウンタ / CPI 内訳表示 | シミュレーション済、実機未 |
| 4 | ミニパイプライン図 (25K の Kanata 風表示) | シミュレーション済、実機未 (下記) |
| 5 | 停止サイクル重み付けホットスポット、トリガ窓 | 未 (任意) |

### 照合 (区切り 1)

```sh
tools/run_pipe_check.sh rv32um_p_div            # veryl test -t <filter> + KANATA_TRACE
python3 tools/pipe_recon.py build/pipe/k.<inst>.log --stats   # 理由別サイクル数と CPI
```

`KANATA_TRACE` では Kanata ログの横に `<log>.pipe` (1 サイクル 1 行、`R` = リタイア、
数字 = 理由) を書く。`pipe_recon.py` は `.pipe` だけから D / X / M の入りサイクルを
復元し、コア自身の Kanata ログと命令単位で比べる。

結果 (2026-11-21): riscv-tests 152 本 (`_slowbus` 込み)、`test_div_flush`、`test_irq`、
`test_irq_shadow` で D / X / M の入りサイクルが全命令一致 (不一致 0、末尾でシミュレーションが
止まった 1 命令を除く)。8 種類の理由はすべて出現。`test_mmu` / `test_lw_chain` /
`test_clint` / `test_plic` は未実行 (メモリ不足でジョブが止められた)。

### 照合で分かったこと

- **このテストベンチではフェッチが律速**: 32 bit 命令は (キャッシュヒットでも) 3 サイクルに
  1 個しか ID に届かず、riscv-tests の CPI は約 3.3、内訳の約 65 % が FETCH。連続して
  届くのは同じ語の C 命令の組だけなので、RAW 停止は C 命令の組でしか起きない
  (`test/data/div_flush_test.S` の case 5)。実機 (TopDdr3) でも同じ FetchUnit なので、
  パイプライントレースで最初に確かめたい点。
- **潜在不具合 (未修正)**: 除算が EX にあるサイクルに古い命令が MEM でトラップすると、
  `exe_busy` が ID/EX レジスタの更新を止めるため除算が捨てられず残る (`div_busy` だけが
  クリアされ、次のサイクルに再開する)。上のフェッチ間隔では除算がトラップ命令の直後に
  並ばないので今は起きない (`test_div_flush` は通る)。フェッチが速くなると表に出る。

### 20K ビルド (区切り 2)

`make rebuild TRACE_PIPE=1` (2026-11-21): Logic 86 % / CLS 96 % / BSRAM 31/46
(既定ビルドの 84 % / 94 % / 30 から FIFO 幅 117 bit で BSRAM +1)、タイミング違反なし
(CPU 27 MHz 制約に対し 28.5 MHz)。実機は未確認。

### 25K ビューア (区切り 3)

- `rvt_decoder` (fpga_samples `rtl/trace`、`external/trace` にコピー): STALL を復号して
  `o_stall_valid/why/n` を出す。`0xxxxx10` は予約 (以前は INST として通っていた)。
  TIME のモード bit 1 を `o_time_pmode` に。
- `rvt_stats`: 語 1490..1497 = 区間内のリタイアのなかったサイクル数 (理由別)。命令数 +
  トラップ数 (語 3, 4) と足すと CPU サイクル数。語 15 bit 29 = pmode。直近 64 レコードの
  meta[31:24] = 直前のレコードからの STALL サイクル数 (255 で飽和)、[23:21] = その中で
  最長の連続の理由。
- ファーム (`eda/trace_viewer_25k/sw/viewer.c`): 命令ミックスの下 (19〜21 行) に CPI と
  理由別の積み上げ棒 + 凡例、直近命令の各行に「+N 理由」、UART の状態行に CPI。STALL の
  ないストリーム (今の 20K フラッシュ) では「no STALL packets」と出るだけで従来どおり動く。
  プログラム 15.4 KB / 16 KiB (`draw_traps` の並べ替え配列を static にしてスタックの
  余裕を確保)。
- 検証: fpga_samples `rtl/trace` の `veryl test` 19 本 (新規 `rvt_pipe` / `rvt_pipe_corrupt`
  と `rvt_stats_pipe*`: 理由別サイクル数と meta のギャップを参照デコーダと照合)、
  `sim/viewer` に `+rvt=<pipe_in.mem>` で描画を確認。
- 互換性: 新しいビューアは古いストリームを読める。古いビューア (今の 25K フラッシュ) は
  STALL を読めないので、20K を `TRACE_PIPE=1` にするときは 25K も更新する。
- 合成 (2026-11-21、既定の DVI 構成): Logic 47 % (従来 42 %) / BSRAM 52/56 (変化なし)、
  タイミング満足 (clk_cpu 40.8 / 40 MHz、pclk_rx 100.2 / 92.7 MHz)。実機は未確認。

### 25K のパイプライン表示 (区切り 4)

下半分 (22〜43 行) の hotspots + last instructions を、Kanata 風の図に置き換える
(パイプライントレースのストリームでは既定でこちら)。H11 ボタンの短押し、UART の `p`、
USB の `P` で旧表示と切り替え。H11 を 2 秒押し続けるとリセット (従来は押すとすぐリセット)。

- 1 行 1 リタイア (直近 21 件)、1 桁 1 CPU サイクル。D / X / M / W を背景色付きの文字で、
  段に留まったサイクルを `-` (古い命令の待ちに巻き込まれた) / `=` (理由の色: ID の RAW、
  EX の除算、MEM のロード / ストア) で描く。トラップは M に `T`。どの命令も段の出入りがない
  3 サイクル以上の区間は `~` 1 桁に畳み、右端 (新しい側) の 119 桁を表示。
- 命令がまだパイプラインに入っていない区間 (ID は空いたがフェッチが届いていない: 直前の命令が
  EX に入ったサイクルから自分の D の前まで) を `f` で描く。ギャップに BRANCH / REDIRECT の
  フラッシュを含むとき (分岐・トラップ後の再フェッチ) は紫、それ以外 (FETCH / STRADDLE) は赤。
  止まっていないのに空いている列の理由が見える (2026-12-23)。
- `rvt_stats` は各レコードの 4 語目 (以前は 25K のタイムスタンプ、ファームは未使用) に、
  直前のリタイアからの停止サイクルの内訳 `pw` = {held[7:0] (LOAD/STORE), store, exbusy[5:0],
  raw[1:0], fetch[8:0] (FETCH+STRADDLE), flush[2:0] (BRANCH+REDIRECT), redirect, straddle, 0}
  を書く (各カウントは飽和)。
- 1 回のギャップ内で MEM に現れる理由の順序は構造上固定 (RAW は生産者の直後、次に他の空き、
  除算待ち、最後にリタイアする命令自身の LOAD/STORE 保持) なので、内訳の数だけで `pipe_recon.py`
  と同じ D / X / M が出る。ファームの `pv_rebuild` と同じ処理を `tools/pipe_view_check.py` に
  書き、全サイクル列からの復元と命令ごとに比較: rv32um div/divu (通常 / slowbus)、
  `test_div_flush`、fpga_samples の `pipe` / `pipe_corrupt` ベクタで不一致 0。
- ファームは 64 bit 除算を自前の `muldiv` に替えて (`__udivdi3` 1.3 KB) と `--gc-sections` で
  15.1 KB / 16 KiB (表示追加前の 15.4 KB より小さい)。
- 合成 (2026-11-28、既定の DVI 構成): Logic 48 % / BSRAM 52/56、タイミング満足 (clk_cpu 47.6 / 40 MHz、
  pclk_rx 97.3 / 92.7 MHz)。シミュレーション (`sim/viewer` + `test_div_flush` の RVT) で描画を確認。
  **2026-12-23 実機で動作確認** (25K flash = この版、20K の coremark 実行中に 6 MIPS / CPI 4.5、
  キャプチャは USB キャプチャ機で 1280×720)。
