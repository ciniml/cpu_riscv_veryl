# Tang Primer 20K / DDR3 Linux の間欠クラッシュ調査記録 (2026-09-06)

TopDdr3 + 自作 DDR3 コントローラ上の Linux が、起動後 40〜50 秒 (init 集中期) に
ユーザプロセス (find / xargs / logger / syslogd / klogd) を SIGSEGV / SIGILL で
稀に落とす件の調査記録。**結論の前に「何が観測され、何が推論か」を分けて記す。**

## 到達点

- 本題の「Tang Primer 20K の実機で Linux がシェルまで起動し、ベンチが走る」は達成
  (microSD → 自作 DDR3 → OpenSBI → Sv32 Linux、CoreMark 1.0 = 12.38、
  "Correct operation validated")。
- 残差: init 集中期に **~5〜7 回 / 3 ブート**の間欠クラッシュ (ユーザ空間の
  ページフォルト、cause 0x0d/0x0f、libc 内)。ログイン到達・以後の動作には影響しない。

## 観測された事実 (証明済み)

1. **DDR3 のスイッチングノイズが他回路を壊す結合が実在する。** ベアメタル診断
   (`user_ddr3`) の数値印字が、DDR3 大量アクセスと**同時に**UART TX FIFO から排出中の
   バイトだけ 0x00 に化けた。印字を DDR3 と時間分離 (各バイト送信後に LSR.TEMT 待ち)
   しただけで完全に消失 (NUL 0)。論理・タイミング・ロード経路・バイナリ・PLL は
   すべて個別に除外済み (下記)。
2. **読み書きどちらのアイも、現状の粒度で「狭い」証拠は無い。**
   - 読出: `run of 2` = 2 slot × 1.684 ns = ちょうど 1 UI = slot サンプリングで示せる
     最大 → フル幅・健全。
   - 書込 (IODELAY 掃引、二点自己較正): **アイ ≥ 2.7〜3.0 ns (≥ 80〜90 % UI)**、
     運用点の late マージン **1.2〜1.34 ns**、設計点は真中心より ~0.25 ns late。
   - 二点較正で **IODELAY の 1 tap = 26〜30 ps** (データシート公称 25 ps ではない) が
     in-situ で判明。25 ps を信じると全 ns 値が ~15〜18 % 過小になる。
3. **ベアメタルの DDR3 メモリテストはキャリブレーション修正以降、一度もエラーを
   出していない** (16 MiB address/random パターン、partial-write、rand-addr、
   retention、RECAL 307 回 FAIL 0、アイ位置ドリフト無し)。
4. **DDR3 の IO 制約 (`pins.cst`) は正しい**: 45 ピンすべて SSTL15 (差動ペア
   CK/DQS0/DQS1 は SSTL15D)、BANK_VCCIO 1.5、PULL_MODE NONE、VREF=INTERNAL は
   双方向 DQ 16 本のみ、DRIVE=8 (SSTL15 のツール固定値)。制約ミスは無い。

## 除外した仮説 (それぞれ指向テストまたは実機 A/B で棄却)

| 仮説 | 棄却の根拠 |
|---|---|
| Core の割込マスクが CSR 書込シャドウで漏れる | `test_irq_shadow` (meip エッジを 40 位相スイープ) で禁止区間に一度も着地せず |
| RTL 論理バグ | Spike lock-step で数億命令不一致 0、`user_ddr3` も sim では正常印字 |
| CPU ドメインのタイミング | CPU 13.5 MHz (余裕 2.3×) でも 0x00 化・クラッシュとも不変 |
| bitstream 配置 | 2 つの build で同一に再現 |
| PLL ジッタ → UART | 通常 build の UART は生 27 MHz 水晶直結なのに再現 |
| CK を 148.5 → 121.5 MHz に下げてアイを広げる | WR_SHIFT 掃引は不変・クラッシュ率も不変 (5 vs 7 / 3 ブート) |
| DRAM ODT (RTT_NOM/RTT_WR) | 同一 bitstream 内の on/off トグル (読み戻しで検証) で無変化 |
| I/O ドライブ強度・スルー | GW2A SSTL15 は DRIVE=8 固定・SLEW 無視 (ツール制約) |
| WR_SHIFT 3 点掃引の「±1 スロットが落ちる = アイが狭い」 | 1 slot = UI/2 なので ±1 は DQS を DQ 遷移に乗せる操作 = 正常でも必ず落ちる。幅は測れない |

## 推論 (未確定) と、確定させる方法

- **推論**: Linux のクラッシュは、上記 1 の同じノイズが原因で、経路は
  「DDR3 読出の稀な 1 ビット誤りがページテーブルエントリ (PTE) に当たる → ページ
  フォルト」が最有力。観測されたクラッシュの形 (ユーザ空間のページフォルト) と整合。
- **ただし**: どの読出がどう化けたかを捕まえたことは無く、ベアメタルの memtest は
  0 エラーのまま。ノイズの被害者が DRAM のデータではなく CPU / キャッシュ / バスの
  論理 (UART と同じ「別の被害者」) である可能性は除外できていない。
- **確定させる方法** (次の調査):
  1. Linux 上で init 相当の負荷を掛けながら、既知パターンの大バッファを継続再検証し、
     化けたアドレス・ビット・「即再読出で直るか (過渡か持続か)」を記録する。
  2. Segfault 時に該当 PTE の実値をダンプして正しい値と比較する (PTE 化けか否かが
     一発で分かる)。

## 測定手順 (再現用)

- 対照設計: 同一 bitstream 内のレジスタトグル (ODT 0x3C bit0、WR_IODLY 0x40) を対照に
  使い、配置差を排除。書込は読み戻しで自己検証 (`[odt=N/rb=M]`、`rb==tap`)。
- 書込アイ: `WR_SHIFT=2` (DQ を +UI/2 プリシフト) で DQS-out IODELAY を 0..127 掃引すると
  early エッジ → 中央 → late エッジを 1 掃引で歩く。`WR_SHIFT=1` の掃引と late エッジ差
  (= 1 slot = 1.684 ns) を取ると ps/tap が in-situ で較正できる。early エッジは
  「DQS 加算遅延 + slot 粒度 WR_SHIFT」では原理的に到達不能 (`WR_SHIFT=3` は RTL で 1 に
  クランプ、かつ +1 UI は BL8 ワードを回転させ全比較失敗)。
- 落とし穴: ベアメタル診断は印字と DDR3 を時間分離しないと数値が読めない。bitstream は
  `build/tagged/` の固定コピーを md5 検証してから焼く (impl/pnr は次の合成で上書き)。
  UART ローダへの `LOAD` は 1 回だけ送る。ユーザプログラムは 4 KiB 上限。

## 決着 (2026-09-12): 合成後の設計で TLB フラッシュが効いていなかった

Ethernet ローダ (`doc/ethernet.md`) で起動を繰り返せるようになり、クラッシュを
統計的に扱えるようになった結果、原因は DDR3 ノイズではなく **MMU の TLB
フラッシュが実機 (合成後) で無効になっていた**ことだった。

- **観測**: SIGILL の mtval (CPU が見た命令語) が、期待アドレスと同じページ内
  オフセットの *別ページ* (ld.so の −9/+5 ページ、libc、ゼロページ) に存在する
  = 仮想→物理の誤変換。ASLR オフで 0/5 ブート、オンで 13/10 ブートと ASLR に
  強く相関 (マッピングの再利用が多いほど古い TLB エントリが当たる)。
- **指向テスト** (`eda/cpu_riscv_ddr3/src/sw/user_flushtest.c`): S-mode で PTE を
  書き換え `sfence.vma` / `csrw satp` 後に同じ VA を呼ぶ → 実機では **5000/5000 回
  古い変換のまま** (対照の「フラッシュ無し」も古いまま = TLB 自体は機能)。RTL
  シミュレーションでは同じテスト (`test_mmu_flush`, `test_mmutest_system`) が通る
  = RTL と合成結果の乖離 (EthMac の TX バイトレジスタと同じ種類の GW2A 合成問題、
  ネットリストは名前が難読化され直接は追えなかった)。
- **修正** (`src/mmu.veryl`): TLB の valid ビットを専用の `always_ff` (フラッシュで
  クリア / ウォーカ完了でセット) に分離し、さらに各エントリに 8 bit の
  **フラッシュ世代番号**を付けてヒット条件に「現在の世代と一致」を加えた (valid
  クリアが失われても世代不一致で無効化される二重化)。どちらか一方で直ったのかは
  切り分けていない。
- **結果** (bitstream c16c0213): `user_flushtest` 0/5000 失敗、`user_mmutest`
  20 ラウンド × 20000 回 不一致 0、Linux ASLR オン **10 ブート連続 signals=0**
  (修正前は 10 ブートで 13 回)。ログイン到達 10/10、カーネル時刻 ~36 s。
- 上記「推論 (未確定)」の DDR3 ノイズ → PTE 化け説は棄却。UART バイト化け (事実 1)
  は別件として残る (Linux 動作には影響なし)。

## 関連

- MMU フラッシュ回帰: `test_mmu_flush` / `test_mmutest_system` (`src/tb_ddr3.veryl`, `test/data/mmutest.hex` = `user_mmutest.c`)、実機は `make user_flushtest-load` / `make user_mmutest-load` (eda/cpu_riscv_ddr3)、繰り返しブートは `tools/ethboot_repeat.sh`
- 割込マスク回帰テスト: `test_irq_shadow` (`src/tb_core.veryl`, `test/data/irq_shadow_test.S`)
- DDR3 側の較正済み実測と IODELAY 診断 RTL: `doc/ddr3_controller.md` §6 (ddr3-controller ブランチ)
- 量産構成は WR_SHIFT=1・IODELAY 無し・ICACHE 8 KiB。IODELAY 診断ビルドのみ
  ICACHE 4 KiB / DCACHE 2 KiB (配線都合)。診断 image は DQS が ~0.25 ns late 寄りなので
  そのまま量産には使わない。
