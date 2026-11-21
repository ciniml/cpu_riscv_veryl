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
| `0 RRR NNN 1` | STALL | NNN=7 なら長さ 1 B | パイプライントレース (エンコーダ `PIPE=1`、`make TRACE_PIPE=1`): 次の INST / TRAP の前にリタイアのなかったサイクルの理由と連続数。doc/pipeline_trace.md |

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
| 1. 最初の疎通 | `Core.o_trace` + Primer 20K ラッパで既存 `easycdr_trace_tx` (WIDTH=64、{insn, pc}、トラップは pc[0]=1 + cause) | **実機でレコード取得** (bootrom の `sd4_command` ループ等、逆アセンブルと一致)。トレース入りビルドで Linux が落ちる件は**このトレースで原因特定** (§6、DDR3 読出取込マージン) |
| 2. RVT 形式 | `RvtEncoder` / `CpuTraceTx` (Veryl) + `tools/rvt_decode.py`、`tools/run_rvt_check.sh` で COMMIT_TRACE と命令単位照合、`test_cpu_trace_link` でリンク層ループバック。MMIO 制御は未 | **実機確認済み** (25K raw キャプチャ + `rvt_decode.py`、下記) |
| 3. 25K 復号・統計 | RVT デコーダ + 統計エンジン + UART ダンプ (fpga_samples `cpu_trace` ワークツリー: `rtl/trace/rvt_decoder` / `rvt_hist` / `rvt_stats` / `rvt_host`、`eda/easycdr_trace` の `RVT=1`、`host/rvt_stats.py`) | **実機確認済み** (下記) |
| 4. DVI 表示 | 表示 CPU、逆アセンブル、辞書圧縮 | **ビューア実装・実機で復号動作確認** (`eda/trace_viewer_25k`、下記。モニタ表示は Pmod DVI 接続待ち、辞書圧縮は未) |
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

**解決済み (2026-11-16): トレース入りビルドで Linux が落ちる件** — 原因は DDR3 読出取込の
マージン不足 (トレース回路自体ではない)。詳細は§6「トレースによるデバッグ事例」。Ethernet ブート
(`tools/ethboot_repeat.sh`、`sim/linux/sd.img`) の結果:

| ビルド | login | 備考 |
|---|---|---|
| main (変更前ビットストリーム) | 4/4 | signal 0 |
| `TRACE_NONE=1` (このブランチ、トレース PLL / TX / OSER なし) | 3/3 | signal 0 → Veryl 0.22.1 や Core 変更は原因でない |
| `CPU_TRACE_P1=1 TRACE_MUTE=1` (TX あり、出力ピン静止) | 3/3 | 2/3 で ld-linux の signal 11 |
| `CPU_TRACE_P1=1` 742.5M (出力トグル) | 0/4 (+0/3) | init / mount の signal 11、カーネル Oops |
| `CPU_TRACE_P1=1 CPU_SLOW=1` (CPU 20.25 MHz) | 0/3 | カーネル起動 0.5〜37 s で Oops |
| `TRACE_NONE=1 CPU_SLOW=1` (トレースなし、CPU 20.25 MHz) | 2/3 | 1 回 illegal instruction Oops |
| `CPU_TRACE_P1=1` + **RD_SEL_ODD 46→47** (ローダで上書き、ビットストリーム同一) | **4/4** | **signal 0** |
| 同 + RD_SEL 44→45 も (偶奇とも +1、ローダで上書き) | 4/4 | signal 0 |
| **修正後** (47c2f7f、校正の中央を切り上げ → 自動で RD_CAL 002f0c2d) `CPU_TRACE_P1=1` | **6/6** | **signal 0** |
| 修正後 `CPU_TRACE_P1=1 CPU_SLOW=1` (修正前 0/3) | **4/4** | **signal 0** |
| IODELAY 中央合わせ (bootrom、遅延 66 / RD_SEL 46 / 48) `CPU_TRACE_P1=1` | **6/6** | **signal 0** |

### 段階 3 の実機確認 (2026-11-17)

25K: fpga_samples ワークツリー `eda/easycdr_trace` で `make RATE=742M5 RVT=1` (Logic 21 %、BSRAM 46/56)。
20K: `make rebuild TRACE_SYNC_LOG2=8` (RVT)。

```sh
host/rvt_stats.py -p /dev/ttyUSB5 --loop 2 --map ~/work/rv32linux_sf/build/linux-5.15.43/System.map
```

Linux 動作中の 3 秒区間の例: 1350 万命令を復号 (4.2 MIPS)、TIME パケットの CPU カウンタと比べて
復号率 100 % (IPC 0.17)、特権別ミックス (アイドル時 S 99.9 %、負荷時 U 34 % / S 64 %)、トラップは
M/S タイマ割込・SBI ecall (`__sbi_set_timer_v02`)・U の ecall / ページフォルト、ホットスポットは
4 KiB ビンで `osq_lock`・`ktime_get` 付近などを関数名付きで表示。復号器は 25K の raw キャプチャ
(bootrom / カーネル / ユーザ、リンク誤り入り) と riscv-veryl のシミュレーション、破損ストリームを
`tools/rvt_decode.py --resync` と照合する Verilator テストで検証 (`rtl/trace/tb_rvt_*.veryl`)。

### 段階 4: 25K トレースビューア (`eda/trace_viewer_25k`、2026-11-17)

25K 単体で 20K の CPU トレースを復号・集計し、1280×720 DVI に表示する。

- `TopViewer` (`src/top_viewer.veryl`): riscv-veryl `Core` (RV32IMC、M のみ、キャッシュなし、50 MHz)
  + `ViewerRam` (16 KiB、GW5A の DPB に推論される真のデュアルポート) + Uart / SysInfo / Clint +
  `TextConsoleHd` (160×45 字、8×16 Terminus フォント、1/8 ブロック・罫線字形、`src/text_console_hd.veryl`)
  + `RvtView` (`rvt_decoder` + `rvt_stats` を CPU から語マップとして読む、`src/rvt_view.veryl`)。
- ファーム (`eda/trace_viewer_25k/sw`、C、12 KB): 0.5 s 毎にスナップショットを取り、復号 MIPS の
  60 秒グラフ、TIME による CPU IPC / 復号率、特権別命令ミックス、トラップ cause、ホットスポット、
  直近命令の逆アセンブル (RV32IMAC + C、`disasm.c`、vmlinux で objdump と照合)、直近トラップを描く。
  UART (115200) に 1 秒毎の状態行。
- 25K ラッパ: EasyCDR RX (pmod2、742.5 Mbps、IP と PLL は fpga_samples から複製)、DVI は **pmod0**
  (pmod1 は pmod2 と同じ bank 6/7 の HCLK グループで、OSER10 の FCLK が EasyCDR と衝突して配置不可)、
  370.83 MHz の PLL + CLKDIV /5 = 74.17 MHz (59.93 Hz)。Logic 42 %、BSRAM 52/56、CPU 50.17 MHz /
  受信 95.1 MHz (制約 50 / 92.7 MHz)。
- シミュレーション: `sim/viewer` (`make run`) が TopViewer + ファームに 25K の raw キャプチャを流し、
  フレームを PPM/PNG に出す。
- 落とし穴: GW5A では `Memory` の 2R+1W 組合せ読出が FF に、同一プロセスで書込と読出をすると
  DPB の WRITE_MODE 2'b10 (未対応) になる → 書込しない時だけ読む。TextConsoleHd の RAM 属性は
  `syn_ramstyle = "block_ram"` でないと FF に落ちる。受信語クロックは 92.71 MHz (50 MHz × 89/48、
  有効率約 80 %) で、74.25 MHz と仮定すると MIPS が 1.25 倍低く出る (rvt_stats.py も修正)。

```sh
make -C eda/trace_viewer_25k              # ファーム + veryl build + ビットストリーム
openFPGALoader --busdev-num <25K> --write-sram eda/trace_viewer_25k/build/tangprimer25k/impl/pnr/trace_viewer.fs
make -C sim/viewer run                    # シミュレーションのフレーム (sim/viewer/out/frame_NN.png)
```

実機 (Linux アイドル中): UART の状態行で link aligned / decoder synced、復号 5.2 MIPS、復号誤り 0。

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

### 段階 2 の実機確認 (25K 無改造、2026-11-17 確認済み)

既存の 25K easycdr_trace の通常キャプチャは K28.1/2/7 以外の K を捨てるので RVT の
SYNC/TIME が落ちる。raw モード (`R 1`) なら全語 ({align, err, 9 bit}) を 16K 語
(742.5 Mbps で約 220 µs) 取れるので、`TRACE_SYNC_LOG2=8` のビルドで短い窓をダンプして
復号する:

```sh
make -C eda/cpu_riscv_ddr3 rebuild TRACE_SYNC_LOG2=8      # 20K: RVT (既定) + SYNC 256 レコード毎
tools/rvt_capture25k.py -p /dev/ttyUSB5 -o cap.kd          # 25K raw キャプチャ → K/D 行 (コンマ・充填除去)
tools/rvt_decode.py --resync cap.kd                        # 誤り後は次の SYNC から再開、同一アドレスの語の一致も検査
```

結果 (bootrom の UART 待ちループ + Linux 起動 1 回の間に 31 窓):

- bootrom ループ: 命令語 11 アドレスすべて `bootrom_ddr3.dump` と一致。
- Linux 起動中 30 窓: 約 4.5 万命令を復号、カーネルの命令語 4429 アドレス中 4428 が vmlinux と一致
  (残り 1 つは実行時パッチ (jump label) の `nop`)。窓あたり 700〜2400 命令 = 3〜11 MIPS。
- 異常 1 件: FPGA 書込直後の最初の窓 (リンク誤り 1 語を含む) で、エントリ 1 つ (3 B) が
  2 回送られていた (直後の相対 JUMP がずれ、次の SYNC で回復)。Core は 1 命令 1 回しかリタイア
  しない (COMMIT_TRACE と同じ信号) ので送信 FIFO / シリアライザか受信側。以後の 29 窓では再現せず、
  原因は未特定 (起動時のリンク側リセット順序を疑っている)。受信側デコーダは SYNC での再同期に頼る。
- TIME パケットは 2^16 サイクル毎なので 220 µs の窓には 0〜1 個。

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

## 6. トレースによるデバッグ事例: Linux クラッシュの原因特定 (2026-11-16)

段階 1 の P1 トレース (25K 側は既存 `easycdr_trace` のまま) がそのまま「FPGA 上でしか起きない
バグ」の決め手になった記録。

### 状況

- 症状: ld.so の `__tunable_get_val` (オフセット 0xbb44 付近) で SIGSEGV、libc で SIGILL、
  カーネル Oops (正当な `csrc sstatus` を illegal instruction と判定、途中アドレスへの分岐など)。
  ユーザ空間のレジスタダンプからは「2 つの `mul` の間で a0 (tunable id 12) が壊れる」ように見えた。
- 再現しなかったもの: Verilator 上の Linux (実機と同じ `ICACHE_PREFETCH=0` / `RECAL=1` /
  クロック比 2.5・2.75・3.67 に合わせた `make DDR3=1 HWCFG=1`、Spike lock-step) は 4 本とも
  不一致なしで login。ベアメタルでの再現試験 (ld.so の該当 84 バイトを DDR3 から M / U+Sv32 /
  S+ページフォルトで実行、乗算器、非同期割込 120 万回、MMU / D-cache 試験、16 MiB memtest) も
  すべて PASS。STA にも違反なし。
- つまり「シミュレーションでは正しく、実機の Linux だけで、特定の命令付近で落ちる」。
  UART に出るのはカーネルのダンプだけで、**落ちる直前に CPU が実際に何を実行したか**が分からなかった。

### トレースの使い方

25K の easycdr_trace はトリガ付きキャプチャを持つ (`trace_view.py --trigger MASK VALUE --post N`、
data & MASK == VALUE で停止し、その前後を BSRAM から吸い出す)。P1 レコードは
`data = {insn[63:32], pc[31:0]}`、トラップは `pc | 1` + `insn = cause` なので、
**「トラップ cause = X」をトリガにすれば、落ちる直前約 1,360 リタイア分の命令列が取れる**:

```sh
cd ~/repos/fpga_samples-cpu_trace/eda/easycdr_trace/host
# トラップ (pc[0]=1) かつ cause の下位 6 bit = 2 で停止、後ろ 600 レコード
python3 trace_view.py -p /dev/ttyUSB5 --width 64 --ts-bits 24 --addr-bits 14 \
    --trigger 0x0000003f00000001 0x0000000200000001 --post 600 -n 1400 -o cap.csv
```

- Linux の起動には数十秒かかるので、`arm` 応答待ちのタイムアウトを 30 s → 600 s に伸ばした
  コピーを使い、Ethernet ブート (`tools/ethboot_repeat.sh`) の直前にバックグラウンドで仕掛けた。
- 20K / 25K とも**ビットストリーム無改造** (P1 ビルドそのもの)。デバッグ用の再合成なしで、
  落ちるビルドをそのまま観測できたのが大きい (このバグは配置・クロック比で出たり消えたりする)。
- 注意: 742.5 Mbps リンクにも誤りがあるので、トリガは偶然一致することがある (今回も
  cause 2 のトリガが別のレコードで一致したが、窓の中に ld.so のクラッシュが入っていた)。
  一致したレコードの周辺を必ず逆アセンブルと照合する。

### 取れた命令列 (抜粋、ld.so は 0x95bbb000 にロード)

```
#1307  ts=5792540ns  pc=95bc6b08 insn=07000793   li   a5,112        ← 正しい
#1308               pc=95bc6b0c insn=02f507b3   mul  a5,a0,a5
  ...
#1317               pc=95bc6b58 insn=0000b7c5   c.j  bb38
#1318  (+90ns)      pc=95bc6b38 insn=07030793   addi a5,t1,112     ← 本来 07000793 (li a5,112)
#1319               pc=95bc6b3c insn=02f50533   mul  a0,a0,a5      ← a5 がゴミ → a0 がゴミ
#1320               pc=95bc6b40 insn=00a707b3   add  a5,a4,a0
#1321               pc=95bc6b45 cause=0000000d                    ← lbu でロードページフォルト
#1322               pc=c0002ed8 ...                               (カーネルのトラップハンドラ)
```

- **実行された命令語そのものが化けていた** (bit 16-17)。レジスタも乗算器も正しく、
  「a0 が壊れる」はこの結果。c.j の 90 ns 後に実行されているので I-cache ヒット
  (= キャッシュに化けた語が入っていた)。同じ値の語 `07000793` が 0xbb08 では正しく実行されている。
- 過去の ld.so クラッシュダンプ 20 件は全部、この語の bit 16 / 17 / 23 の組合せ
  (`tp+112` = 07020793、`t1+112` = 07030793、`t1+120` = 07830793) で説明できた。
- 同じ方法で libc の SIGILL (0x407ce: `0ffdf593` → `0ffd9593`、bit 13-14) と
  カーネル Oops (0xc0033138: `c.beqz` `c395` → `c391`、bit 2、命令の途中 c003313c へ分岐) も
  命令語の化けと確認。

### 化けたビットの正体

DDR3 は x16、BL8 で 16 B ラインを 8 ビート (各 16 bit) で返す。化けたビットは
**直前のビートの同じビット位置の値**だった:

- ld.so 0xbb38 の上位半語はビート 5 (正 0x0700)。化けた bit 0/1/7 はビート 4 (0x0793) の値。
- libc 0x407ce のビート 7 (正 0xf593 → 0x9593)。化けた bit 13/14 はビート 6 (0x1ca0) の値。

= **奇数ビートを早すぎるスロットで取り込んでいる** (前ビートが残っている)。

### 確認

- `user_ddr3pat` (この 3 つのクラッシュ箇所の 16 B ライン + ランダムを 1 MiB に敷き詰め、
  D-cache ミスで読み返し、RD_SEL / RD_SEL_ODD を ±1 振る):
  偶数 43 で失敗 / 44・45 で成功 (校正値 44)、奇数 45 で失敗 / 46・47 で成功 (校正値 46)。
  **校正値は両方とも通過窓の下端** (`ddr3_controller.md` §3.1 の「一致区間の中央」は 2 スロット
  幅だと先頭側に切り捨てる)。ベアメタルでは校正値でも 0 エラー = マージン 0 スロット。
- `user_ethload` に `-DRDCAL_DO=1` (Linux にジャンプする直前に RD_CAL の奇数側を +1) を足した
  ローダで P1 ビットストリームをそのまま起動 → **4/4 login、signal 0** (校正値では 0/7)。
- トレース送信の 742.5 Mbps トグル (と CPU_SLOW の追加 PLL) が電源 / 基準ノイズを増やし、
  境界にあった取込点を割らせていた。TRACE_NONE は通り、MUTE (カンマは送る) は時々落ち、
  P1 (データを送る) は必ず落ちる、という依存関係もこれで説明がつく。
  データパターン依存なので、同じ命令で毎回落ち、ランダムパターンの memtest には出なかった。

### 修正 (47c2f7f)

`Ddr3Ctrl` の校正で一致区間の中央を**切り上げ** (`(first + last + 1) / 2`) にした。2 スロット窓では
後ろ側 (偶数 45 / 奇数 47) を選ぶ。3 スロット以上の窓は従来と同じ。修正後の `user_ddr3pat` では
校正値 002f0c2d で 0 エラー、-1 側は通り、+1 側 (偶数 46 / 奇数 48) で失敗する。窓自体は 2 スロットの
ままなので、今度は窓の上端にいる。ただし実機の Linux (トレース出力トグル、CPU_SLOW) では上端側で
落ちていない。

その後 DQ 入力に IODELAY を入れ、bootrom が目の中央に合わせるようにした (`ddr3_controller.md` §3.2)。
実測の目は約 120 段 (≈ 3.4 ns、ビート周期のほぼ全部) で、遷移は 10 段 (≈ 0.3 ns) 程度しかなく、
以前の取込点はその遷移のすぐ隣にいた。中央合わせ後は両縁まで約 60 段。

### 教訓

- 「シミュレーションでは正しい / 実機だけで落ちる」バグでは、**落ちる直前の実際の命令列**が
  一番情報量が多い。レジスタダンプからの推論 (乗算器・割込・MMU を疑った) は数日分外れた。
- トレースは**入力 (命令語)** まで記録しているのが効いた。PC だけのトレースなら
  「正しい PC 列で、結果だけおかしい」としか見えなかった。RVT (段階 2) でも
  命令語を出すモードを残す。
- トリガ付きキャプチャは無改造ビットストリームで使える。クラッシュ時のトラップ cause を
  トリガにするのが定石。
- メモリ試験はランダムパターンだけでなく、**実際に壊れた語を含むライン**のパターンで
  掃引する (隣接ビートの組合せに依存する取込誤りはそうしないと出ない)。

関連コミット: cb278a6 (HWCFG シミュレーション、RECAL=0、ld.so 再現試験)、7fa57a4
(`user_ddr3pat`、`user_irqtest`、`user_ethload` の RD_CAL シフト、`ethboot_repeat.sh` の `LOADER=`)。
