# CPU トレース出力 (EasyCDR → Tang Primer 25K でリアルタイム表示)

riscv-veryl のリタイア命令 (PC / 命令語 / トラップ) を 1 本の差動ペアで
リアルタイムに送り出し、Tang Primer 25K が EasyCDR (ソフト CDR) で受けて
統計を取り、DVI に実行状態を表示するデモ。物理層とリンク層は fpga_samples
`eda/easycdr_trace` (8b10b + K28.5、Nano 9K → 25K で実機確認済み) をそのまま使う。

## 全体構成

```
Primer 20K (riscv-veryl TopDdr3)                     Tang Primer 25K
Core.o_trace ─► エンコーダ ─► 非同期 FIFO ─► 8b10b    EasyCDR ─► 語整列/8b10b 復号
 (MEM/WB レジスタ) (27 MHz)    (BSRAM)    (99.9 MHz)    ─► トレース復号 ─► 統計 ─► 表示 CPU ─► DVI 720p
               OSER10 ─► LVPECL33E ─► Dock pmod1 ─► ExtEasyCDR ═USB-C═ ExtEasyCDR ─► 25K pmod0
```

## 1. トレース形式と帯域

CPU 27 MHz、コミットは 1 命令 / サイクルが上限 (MEM が唯一のコミット点)。
Linux (DDR3 + キャッシュ) では IPC 0.22〜0.28 (doc/cache.md) = 平均 6〜7.5 MIPS、
キャッシュに乗ったループで瞬間的に IPC ≈ 1 (27 MIPS)。

リンク実効帯域: 1 Gbps = 100 M シンボル/s × 15/16 (コンマ) = 93.75 MB/s =
**CPU 1 サイクルあたり 3.47 B** (742.5 Mbps なら 2.58 B)。

| 形式 | B/命令 | 溢れない IPC 上限 (1G / 742.5M) |
|---|---|---|
| A. 毎命令 PC + 命令語 | ≈ 8 | 0.43 / 0.32 |
| B. PC 暗黙 + 命令語 (段階 2 の暫定) | ≈ 4 | 0.87 / 0.65 |
| **C. フロー形式 (RVT)** | **≈ 1** | **> 1 (CPU 最大レートで溢れない)** |
| C + 命令語辞書 | ≈ 1.2 | > 1 |

E-Trace / N-Trace の分岐マップ方式は復号側にプログラムイメージが要る (25K には
Linux カーネルを置ける RAM が無い) ため、「不連続点だけアドレスを送る」考え方を
残し、命令ごとに 4 bit (長さ 1 + 分類 3: ALU / LOAD / STORE / BRANCH / JAL(R) /
MULDIV / AMO / SYSTEM) を足してイメージ無しで PC 列を完全復元できる形にする。

RVT パケット (案、段階 2 で確定): RUN (連続 n 命令の 4 bit コード)、JUMP
(不連続点の飛び先、zigzag 可変長差分 / 絶対、特権変化)、TRAP (cause + tval)、
WORD (命令語)、SYNC (専用 K コード: 絶対 PC・特権・命令数・サイクル数・辞書
リセット、約 4096 命令毎と再同期時)、OVF (専用 K コード: 捨てた命令数、直後に SYNC)。

### RVT v1 符号 (段階 2)

すべてリンク層 (8b10b、K28.5 コンマ / K28.3 充填は受信側で除去) の上のバイト列。
1 命令 1 バイトを基本とし (CPU 最大レートでも 1 B/サイクル < 3.47 B/サイクル)、
RUN へのニブル詰めはしない (エンコーダを単純に保つ)。

| 先頭バイト | 名前 | 後続 | 意味 |
|---|---|---|---|
| `0 L CCC W 00` | INST | W=1 なら命令語 2 B (L=0) / 4 B (L=1) | 1 命令リタイア。L = 32 bit 命令、CCC = 分類 (0 ALU,1 LOAD,2 STORE,3 BRANCH,4 JAL/JALR,5 MULDIV,6 AMO,7 SYSTEM) |
| `10 PP 0 SSS` | JUMP | SSS=1..3: 直前の命令の PC からの符号付き差分 (半語単位) SSS バイト、SSS=4: 絶対 PC 4 B | 次の INST / TRAP の PC と特権 PP。不連続 (pc ≠ 直前 pc + 長さ)、特権変化、トラップ直後に出す |
| `110 I CCCC` | TRAP | tval 4 B (I=0 かつ code ∈ {0,1,2,4,5,6,7,12,13,15} のとき) | 次の PC (予想位置または JUMP 先) の命令がトラップした (実行されていない)。I = 割込 |
| `1110 0000` | FLUSH | — | 直前の INST が SFENCE.VMA / satp 書込 / FENCE.I をコミット (命令語辞書を捨てる) |
| K23.7 (0xF7) | SYNC | flags 1 B {bit1:0 特権, bit2 lost}、PC 4 B | 再同期点。次の INST / TRAP の PC と特権。lost = 直前に取りこぼしあり |
| K27.7 (0xFB) | TIME | ver/mode 1 B {7:4 ver=1, bit0 W}、命令数 4 B、サイクル 4 B | リタイア空きサイクルに定期送出。命令数は取りこぼし分も含むので、受信側は復号数との差で LOST を出す |

多バイト値はすべてリトルエンディアン。エンコーダは 1 リタイアにつき最大 12 B
(SYNC 6 + INST 1 + 命令語 4 + FLUSH 1、または SYNC 6 + TRAP 1 + tval 4 等) を
1 エントリ (長さ + 先頭 K フラグ + 12 B) として非同期 FIFO に書き、リンク側が
1 B/サイクルで送る。FIFO 満杯ならそのリタイアを捨てて次の受理で SYNC (lost=1)。

取りこぼし: 既定は FIFO に入らなければ捨てて OVF + SYNC で再同期 (25K は
LOST n (x%) を表示)。オプションで STALL モード (MEM 段を止めて無損失、タイミングは
変わる)。命令語辞書 (段階 4) は送信側に「最近送った PC」のタグ表だけ持ち、
satp 書込 / SFENCE.VMA / FENCE.I / OVF で両側フラッシュ (`TraceRetire.flush`)。

## 2. 物理層

- **742.5 Mbps が既定** (27 MHz × 55/4 × 2、25K は `tangprimer25k_742m5` ビットストリーム)、
  999 Mbps (27 × 37/2 × 2) は `make rebuild TRACE_RATE=1G`。8b10b、1 レーン。
  実機 (2026-11-16) で 999 Mbps は飽和負荷時に余裕がなかった (下の「実機確認」)。
- 送信: OSER10 + ELVDS_OBUF (LVPECL33E DRIVE=16)。rPLL を 1 つ追加 (VCO 742.5 / 999 MHz) +
  CLKDIV /5。
- **Dock の Pmod 差動ペア** (riscv-veryl の 20K ピンレポートから): pmod0 / pmod1 は
  ピン 1/7・2/8・3/9・4/10 がすべて真性ペア (pmod0 = bank 3、pmod1 = bank 2、3.3V)。
  pmod2 / pmod3 は一部のみ。ExtEasyCDR を **pmod1** に挿し、TX = ピン 2/8 = レーン L1
  = IOR17 (R11 = A パッド = L1_P → 極性反転不要)。番号は fpga_samples
  `eda/targets/tangprimer20k/pmod_ports.csv` (シルクと違うことがあるので FPGA ピン名で確認)。
- パッシブ USB-C ケーブルのクロス (TX2↔RX2) で 25K 側のレーン L0 に届く。実測は
  10 cm で誤り 0。長いケーブルは `link_ber.py` で確認する。
- 25K 側: EasyCDR 受信 = pmod0 (BANK0/1 の HCLK)、Pmod DVI 送信 = pmod1 (BANK6/7)。
  EasyCDR の 4 相クロックは HCLK グループを使い切るので受信と DVI は別グループにする。

## 3. CPU 側

- `Core.o_trace : riscv_pkg::TraceRetire` = {valid, trap, pc, insn, priv, cause, tval,
  flush}。MEM/WB レジスタから直接出す (コア内の組合せパスへの追加なし)。
  trap = コミット点でトラップを取った命令 (実行されていない、pc = epc)。
  不連続点の判定 (pc ≠ 直前 pc + 長さ) は外側のエンコーダで行う。
- `TopDdr3.o_trace` → ボードラッパ (`eda/cpu_riscv_ddr3/src/tangprimer20k/top.sv`)。
- リンク層 RTL は fpga_samples `rtl/trace` を `external/trace` (+ 8b10b を
  `external/displayport_8b10b`) にコピー (Veryl 依存、生成物は `dependencies/`)。
- リソース見積 (最終形): ≈ 1,000 LUT (5%)、BSRAM 2〜3。Primer 20K は Logic 80% /
  CLS 91% なので配線が最大のリスク。通らなければトレース版ビルドで EthMac を外す。

## 4. 受信・表示 (Tang Primer 25K)

デコーダ → 命令ミックス (8 分類 × 長さ × U/S/M)、ホットスポット (1024 ビン、
base/shift 可変、減衰付き)、直近 64 命令ウィンドウ、PC→命令語キャッシュ、
トラップ cause 別カウンタと直近ログ、MIPS / IPC (SYNC から)、リンク健全性。
表示は 25K 上の riscv-veryl Core (RV32IC 小構成) が MMIO で統計を読み、
1280×720 / 8×16 フォント 160×45 字 + 1/8 ブロック字形の棒 + 1 bit ビットマップ
(時系列グラフ) を描く。逆アセンブラは C。

画面: 時系列 (直近 60 秒の MIPS / IPC / 特権比率)、命令ミックス、PC 中心の
逆アセンブル (ジャンプ矢印・分岐成立率)、推定コールスタック (JAL/JALR の
call/return から影スタック、コンテキストスイッチで崩れるので「推定」)、
ホットスポット (System.map を UART で入れれば関数名)、アドレス空間ヒートストリップ、
トラップティッカ。ページ切替: 概要 / ホットスポット詳細 / トリガ付き凍結リスト
(例: page fault の直前 64 命令)。HUB75 64×32 にヒートマップ (任意)。

PC 側 (オフライン): UART (将来 USB HS) でダンプ → Python 参照デコーダ →
Spike commit log 形式 (`cosim_compare.py`) / Perfetto trace JSON / speedscope。

## 5. 段階計画と状態

| 段階 | 内容 | 状態 |
|---|---|---|
| 0. 物理層 | fpga_samples `easycdr_trace` に `TARGET=tangprimer20k` 送信デモ (ワークツリー `cpu_trace`)。25K は既存ビットストリーム | **実機確認済み** (ctrl_test ALL OK、誤り率は下表) |
| 1. 最初の疎通 | `Core.o_trace` + Primer 20K ラッパで既存 `easycdr_trace_tx` (WIDTH=64、{insn, pc}、トラップは pc[0]=1 + cause) | **実機でレコード取得** (bootrom の `sd4_command` ループ等、逆アセンブルと一致)。ただし **トレース入りビルドで Linux が不安定** (下記、未解決) |
| 2. RVT 形式 | `RvtEncoder` / `CpuTraceTx` (Veryl) + `tools/rvt_decode.py`、`tools/run_rvt_check.sh` で COMMIT_TRACE と命令単位照合、`test_cpu_trace_link` でリンク層ループバック。MMIO 制御は未 | 実装中 (シミュレーションで照合) |
| 3. 25K 復号・統計 | RVT デコーダ + 統計エンジン + UART ダンプ | 未着手 |
| 4. DVI 表示 | 表示 CPU、逆アセンブル、辞書圧縮 | 未着手 |
| 5. 仕上げ | STALL、フィルタ、シンボル、HUB75、PC 出力 | 未着手 |

### 実機確認 (2026-11-16)

ExtEasyCDR: Primer 20K Dock pmod1 ⇔ USB-C ⇔ 25K pmod2。8b10b 誤り (25K の `L` 診断、毎秒):

| 送信側 | 999 Mbps | 742.5 Mbps |
|---|---|---|
| fpga_samples 20K デモ (リンク使用率 ~1%) | 4e-9 | 0 |
| 同 `STRESS=1` (リンク飽和、静かなデザイン) | ~1e-5 | 0 |
| CPU デザイン (段階 1、リンク飽和) | 6e-3 超 (計数飽和、整列外れあり) | 起動相で変動: UART 待ち 0〜2k/s、SD 読込 / Ethernet イメージ検証 (DDR3 大量アクセス) 1万〜12万/s、Linux 動作中 0〜600/s |

誤りは DDR3 / SD のアクセス量に連動する (SD ピンの DRIVE 8→4 で SD 読込時は半減したが Linux 中は不変、
戻した)。RVT 復号は誤り後に次の SYNC まで捨てるので、`TRACE_SYNC_LOG2=8` 程度 (オーバーヘッド < 3%)
にして損失を数 % に抑える前提で段階 3 を設計する。

**未解決: トレース入りビルドで Linux が落ちる**。Ethernet ブート (`tools/ethboot_repeat.sh`、
`sim/linux/sd.img`) の結果:

| ビルド | login | 備考 |
|---|---|---|
| main (変更前ビットストリーム) | 4/4 | signal 0 |
| `TRACE_NONE=1` (このブランチ、トレース PLL / TX / OSER なし) | 3/3 | signal 0 → Veryl 0.22.1 や Core 変更は原因でない |
| `CPU_TRACE_P1=1 TRACE_MUTE=1` (TX あり、出力ピン静止) | 3/3 | 2/3 で ld-linux の signal 11 |
| `CPU_TRACE_P1=1` 742.5M (出力トグル) | 0/4 | init / mount の signal 11、カーネル Oops |

| `CPU_TRACE_P1=1 CPU_SLOW=1` (CPU 20.25 MHz) | 0/3 | カーネル起動 0.5〜37 s で Oops (27 MHz より悪化) |
| `TRACE_NONE=1 CPU_SLOW=1` (トレースなし、CPU 20.25 MHz) | 2/3 | 1 回 illegal instruction Oops |

`user_ddr3` の掃引・メモリテストは出力トグル中も PASS (RD_SEL 窓 44〜45 は main と同じ)。
CPU を遅くしても直らず (むしろ悪化)、**トレースなしでも CPU 20.25 MHz で落ちる**ので、CPU 側の
タイミング余裕不足ではなく、ベースデザインにクロック比 / 配置依存の潜在バグがあり、トレース回路は
それを顕在化させているだけと見ている (CPU↔DDR3 / キャッシュ / MMU 周り、FPGA のみで再現)。

### ビルド (Primer 20K)

```sh
cd eda/cpu_riscv_ddr3
make rebuild                       # RVT v1 (既定)
make rebuild CPU_TRACE_P1=1        # 段階 1: easycdr_trace レコード (既存 25K UI で読める)
make rebuild TRACE_SYNC_LOG2=8     # SYNC を 256 レコード毎に (短い raw キャプチャ用)
make rebuild TRACE_RATE=1G         # 999 Mbps (既定 742.5 Mbps)
make rebuild TRACE_MUTE=1          # 診断: 出力を GPIO bit31 でゲート (リセット後 0 = 静止)
make rebuild TRACE_NONE=1          # 診断: トレース PLL / TX / OSER を外す
make rebuild CPU_SLOW=1            # 診断: CPU を rPLL 20.25 MHz に (UART 分周は追従、DT の timebase は 27 MHz のまま)
```

オプションは環境変数で project.tcl に渡るだけなので、切替時は `rebuild` (ソースの
タイムスタンプが変わらないため `make` では再合成されない)。

### シミュレーションでの照合

```sh
tools/run_rvt_check.sh rv32mi_p_scall          # veryl test -t <filter> + RVT 復号 + 照合
tools/run_rvt_check.sh test_irq build/rvt noword   # 命令語なしモード
veryl test -t test_cpu_trace_link              # CDC + 8b10b ループバック、FIFO あふれ
```

`run_rvt_check.sh` は `+define+COMMIT_TRACE+RVT_DUMP` で SimTop に `RvtEncoder`
(SYNC 64 / TIME 128 周期、FIFO 満杯なし) を付け、エントリを `RVT k len hex` 行で
出力し、`tools/rvt_decode.py --compare` がコミットログと命令単位で突き合わせる
(シミュレーション終了直前の最大 2 レコードの欠けは許容)。

### 段階 2 の実機確認 (25K 無改造)

既存の 25K easycdr_trace の通常キャプチャは K28.1/2/7 以外の K を捨てるので RVT の
SYNC/TIME が落ちる。raw モード (`R 1`) なら全語 ({align, err, 9 bit}) を 16K 語
取れるので、`TRACE_SYNC_LOG2=8` のビルドで短い窓をダンプして `rvt_decode.py` に
`K xx` / `D xx` 行 (K28.5 / K28.3 除去) として渡す。

### 段階 1 の使い方

ExtEasyCDR を Primer 20K Dock の pmod1 と 25K の pmod2 (既存 easycdr_trace の
受信位置) に挿し、USB-C ケーブルで結ぶ。25K には fpga_samples の既存
`easycdr_trace` (tangprimer25k) ビットストリーム。Web UI (`host/web/index.html`)
または `host/trace_view.py` で取り込み、信号マップに
`eda/cpu_riscv_ddr3/src/tangprimer20k/cpu_trace_p1.map` (pc:32, insn:32、
ハッシュ 0x514818d5) を使う。タイムスタンプは CPU の 27 MHz サイクル。
記録は 1 リタイア 1 レコード (同じ値が続くと 1 つにまとまる) で、
レコード 12 シンボル = 約 8.3 M レコード/s が上限なので、IPC の高い区間は
FIFO (512) が溢れて K28.2 になる (段階 2 の RVT で解消)。
