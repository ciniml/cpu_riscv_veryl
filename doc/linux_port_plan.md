# Linux 起動に向けた不足機能の調査・検討

対象: `src/core.veryl` (RV32IC + Zicsr、M-mode 相当のみ) を拡張し、
「遅くてもよいので最低限 Linux が起動する」状態にする。

本書は **現状の棚卸し → 2 つの到達ルート → 必要機能一覧 → メモリ系 →
ペリフェラル → リソース見積 → ソフト側 → 段階的な実装順序** の順に整理する。

---

> **進捗メモ (2026-09-02)**: §4.3 バス構造 (BusIf 化) と §8 ステップ 1
> (トラップ機構の作り直し、M/U-mode、CSR 群、`CsrUnit` 分離) は実装済み。
> riscv-tests rv32mi は shamt (RV64 専用) 以外すべて pass、割込は
> `test_irq` で検証。ステップ 2 (M/A 拡張) も 2026-09-03 に実装済
> (rv32um/rv32ua pass、Spike 突き合わせ一致)。§1 の棚卸しは着手前の状態を
> そのまま残してある。ステップ 3 (CLINT + 16550 UART) も 2026-09-03 に実装済。
> ステップ 6 (S-mode)、7 (Sv32 MMU)、8 (PLIC) も 2026-09-03 に実装済。
> コア側の機能は揃ったので、残りは §8 のステップ 0 (Primer 20K + DDR3) と
> その上での OpenSBI / Linux ブート。**シミュレータ上では nommu Linux
> (mini-rv32ima イメージ) と、OpenSBI + Linux 5.15 (Sv32、glibc/busybox)
> の両方がログインしてシェルが使える状態まで起動済み (`doc/linux_sim.md`)。**

## 1. 現状の棚卸し (2026-09 時点、着手前)

### 1.1 あるもの

| 項目 | 状態 | 場所 |
|---|---|---|
| RV32I 5 段パイプライン | 完成、riscv-tests rv32ui 全 pass | `src/core.veryl` |
| C 拡張 | 完成、rv32uc pass | `src/c_decoder.veryl` |
| Zicsr | CSRRW/S/C(I) の RMW、MEM 段で書込 | `core.veryl:707-760` |
| CSR | mstatus (bit3/7 のみ), mie, mip (meip のみ), mtvec, mepc, mcause, mtval (HW からは未設定), mscratch, misa (RO) | `riscv_pkg.veryl:99-111` |
| 割込 | `i_interrupt_in` → mip.meip、ID 段で検出し EX 段で mtvec へ分岐、mepc/mcause/mpie 更新 | `core.veryl:329-347, 728-735` |
| MRET | mstatus.mie ← mpie、mepc へ分岐 | `core.veryl:394, 736` |
| FENCE / FENCE.I | NOP (キャッシュ無し) | |
| メモリ | 8 KiB BSRAM、命令/データ 2 ポート、1 サイクル | `src/memory.veryl` |
| バス | `DMemDecoder` で固定アドレス範囲を分配、書込は ready 無し | `src/dmem_decoder.veryl` |
| UART | 独自レジスタ (seccamp 互換)、RX 非空 → meip | `src/uart.veryl` |
| bootrom + UART ローダ | 4 KiB までのユーザプログラムを 0x0 にロード | `eda/cpu_riscv_veryl/src/sw/` |

### 1.2 無いもの / Linux 的に問題のあるもの

- **ECALL は「シミュレーション終了」用のハック**である。IF 段で
  `fetch_inst == ECALL_INST` を見て即座に mtvec へ飛び (`core.veryl:244`)、
  `o_exit` を立てる (`core.veryl:1047`)。**mepc は更新されない**
  (`csr_mepc` の HW 更新は割込経路 `exe_reg_pend_int` のみ)。mcause=11 は
  MEM 段の CSR 書込経路で遅れて書かれる。パイプラインのフラッシュもしない。
  → システムコールとして機能しない。例外機構を作り直す必要がある。
- **同期例外が ECALL 以外存在しない**。不正命令、EBREAK、ミスアライン
  (fetch/load/store)、ロード/ストアフォルト、ページフォルトはいずれも無い。
  `tools/build_riscv_tests.sh` の `SKIP_RV32MI` に illegal / ma_fetch /
  mcsr / sbreak / ma_addr 系が並んでいるのがそのまま欠落リスト。
- **特権モードの概念が無い**。mstatus.MPP/MPIE/MIE のうち MIE/MPIE しか
  無く、U-mode も S-mode も無い。
- **M 拡張 (MUL/DIV) と A 拡張 (LR/SC, AMO) が無い**。mainline Linux の
  `arch/riscv/Makefile` は RV32 で `-march=rv32ima…` を強制するため、
  カーネルは MUL/DIV/AMO を普通に発行する。
- **タイマ割込が無い** (mip.mtip / mtimecmp 無し)。SysInfo の CYCLE は
  読出専用カウンタでしかない。
- **ソフトウェア割込 (msip)、mvendorid/marchid/mimpid/mhartid、
  mcounteren、cycle/time/instret CSR** が無い。
- **WFI** 未実装 (不正命令扱いでもトラップしないので暴走する)。
- **メモリが 8 KiB**。Linux (nommu 最小構成でもカーネル 1–2 MB +
  initramfs) には最低数 MB が要る。
- **バスに back-pressure が無い**。命令側は `i_imem_valid`、データ読出は
  `i_dmem_rvalid` で待てるが、**書込は 1 サイクルで完了する前提**
  (`o_dmem_wen` を受ける側に ready が無い)。遅い外部 RAM を繋ぐには
  書込 ready (または write-buffer full による stall) が要る。
- **FPGA リソース**: 現行ビットストリームで LUT 7182/8640 (84%)、
  CLS 88%、BSRAM 14/26。DVI テキストコンソール + HUB75 込みの数字なので、
  Linux 向け拡張と同居はほぼ不可能 (§6)。

---

## 2. 到達ルートの選択

Linux が RISC-V 上で動く形は大きく 2 つある。

### ルート A: nommu Linux を M-mode で動かす (`CONFIG_RISCV_M_MODE=y`, `CONFIG_MMU=n`)

- mini-rv32ima (rv32ima + CLINT + 8250 UART だけの ~1000 行エミュレータ)
  が Linux を起動するのと同じ構成。ハードウェア要件は
  **rv32ima + M/U-mode + 完全な M-mode トラップ + CLINT + UART** で足りる。
- S-mode、MMU (Sv32)、PLIC、SBI ファームウェアは **不要**。
- ユーザランドは bFLT (elf2flt) または static-PIE。buildroot の
  `riscv32 / nommu` 設定で busybox が作れる。
- fork() が使えない (vfork のみ)、メモリ保護なし、という nommu の制約は
  「最低限 Linux が動く」目的では許容範囲。

### ルート B: S-mode + Sv32 MMU + OpenSBI (通常の RISC-V Linux)

- ハードウェア要件は A に加えて **S-mode 一式 (sstatus/stvec/sepc/scause/
  stval/sscratch/sie/sip/satp/scounteren)、medeleg/mideleg、SRET、
  SFENCE.VMA、Sv32 ページテーブルウォーカ + TLB、ページフォルト 3 種、
  mstatus.SUM/MXR/MPRV、PLIC (UART 割込を S-mode に届ける)**。
- ファームウェアは OpenSBI (fw_jump) か自作ミニ SBI。
- ユーザランドは普通の ELF、fork() 可。

### 推奨: A → B の段階構築

B の要件は A の要件を完全に包含している (M-mode トラップ、rv32ima、CLINT、
外部 RAM、キャッシュ、ブート経路は共通)。したがって

1. まず A で **「Linux のバナーとシェルが出る」ところまで到達**し、
   メモリ系・トラップ系・ソフト側の toolchain を確定させる。
2. その上に S-mode / MMU / PLIC を積んで B に進む。

とすると手戻りが最小で、各段で riscv-tests と実機で検証できる。
ユーザの要望に MMU / S-mode / PLIC が挙がっているので B を最終ゴールと
し、本書の機能一覧は B まで書く。

---

## 3. 必要機能一覧 (コア側)

凡例: **A** = ルート A で必須、**B** = ルート B で追加必須、△ = 省略・簡略可。
LUT 見積は LUT4 換算のおおまかな目安 (VexRiscv / picorv32 系の実測経験値)。

### 3.1 トラップ機構の作り直し (A)

| 機能 | 必須 | 内容 |
|---|---|---|
| 精密例外 | A | 例外は **EX または MEM 段で 1 箇所に集約**して判定し、当該命令より若い命令をフラッシュ、古い命令は完了させる。現在の IF 段 ECALL 検出と `o_exit` 直結は撤廃 (シミュ終了は `tohost` 相当のメモリ書込か専用 CSR に置換)。 |
| ECALL | A | mcause = 8 (U) / 9 (S) / 11 (M) をモードで切替。mepc = 当該 PC。 |
| EBREAK | A | mcause = 3。カーネルの BUG()/WARN() が使う。 |
| 不正命令 | A | 未定義 opcode、存在しない CSR、権限外 CSR (S/U から M CSR)、読出専用 CSR への書込。mtval = 命令ビット。**OpenSBI と Linux はこれで機能検出をするので必須**。 |
| ミスアライン fetch | A | JALR/分岐先が 2 バイト境界外 (C 有効時)。mcause = 0。 |
| ミスアライン load/store | A | mcause = 4 / 6、mtval = アドレス。HW 対応 (多サイクル化) は不要、トラップ後にファームウェア/カーネル (`CONFIG_RISCV_MISALIGNED`) が emulate。 |
| load/store アクセスフォルト | △ | 未マップ番地へのアクセスに mcause 5 / 7。デバッグ性向上のため推奨。 |
| 割込の取込タイミング | A | 割込を「次に ID を通過する命令」に紐付ける現方式は維持可だが、**stall 中・分岐直後・straddle 中に割込が来た場合**の mepc 正当性を再確認する。mip は非同期に変わるので mie/mstatus.MIE と合わせて 1 段レジスタで同期化。 |
| WFI | A | NOP、または割込ペンディングまでの stall。どちらでも可。 |
| mtval の HW 設定 | A | 現在は CSR 書込のみ。例外側からも書く。 |

### 3.2 CSR / 特権モード (A: M/U、B: +S)

| 機能 | 必須 | 内容 |
|---|---|---|
| 特権モードレジスタ (2 bit) | A | M / U (A)、+ S (B)。CSR アクセスと ECALL cause、割込許可判定に使う。 |
| mstatus 全フィールド | A/B | MIE, MPIE, **MPP** (A)、SIE, SPIE, **SPP, SUM, MXR, MPRV** (B)。TVM/TW/TSR は 0 固定可。FS/XS は 0 固定 (F 無し)。 |
| MRET の完全化 | A | mode ← MPP、MIE ← MPIE、MPP ← U。 |
| mvendorid / marchid / mimpid / mhartid | A | 0 / 0 / 0 / 0 でよい。**Linux は mhartid を必ず読む**。 |
| mie / mip 全ビット | A/B | MSIP/MTIP/MEIP (A)、SSIP/STIP/SEIP (B)。mip.SSIP は S-mode から書込可 (sip 経由)。 |
| mcounteren / scounteren | A/B | cycle/time/instret を下位モードに開放するマスク。 |
| cycle / time / instret (+h) | A | rdcycle/rdtime を発行される。**time は CLINT の mtime をそのまま返す**のが簡単 (S-mode で trap → SBI emulate より圧倒的に速い)。 |
| medeleg / mideleg | B | 例外・割込の S-mode 委譲。委譲時は sepc/scause/stval/sstatus.SPP/SPIE を更新して stvec へ。 |
| S-mode CSR 群 | B | sstatus (mstatus のビューとして実装)、sie/sip (mie/mip のマスク付きビュー)、stvec、sscratch、sepc、scause、stval、satp、scounteren。 |
| SRET | B | mode ← SPP、SIE ← SPIE。 |
| menvcfg / mseccfg / pmpcfg* / pmpaddr* | △ | 実装しない場合、**アクセスで不正命令トラップ**を上げること (OpenSBI はトラップで存在検出する)。PMP 0 本なら U/S-mode の物理アクセスは全て許可される (仕様通り)。 |

### 3.3 命令拡張 (A)

| 機能 | 必須 | 内容 / 見積 |
|---|---|---|
| M 拡張 | A | MUL/MULH/MULHSU/MULHU は GW1NR-9C の DSP (MULT18x18 ×2 で 32×32) を使えば LUT ほぼゼロ、1〜2 サイクル。DIV/DIVU/REM/REMU は 32 サイクル逐次除算器 (~250 LUT) で十分。EX 段に多サイクル stall を追加する。 |
| A 拡張 | A | 単一ハートなので **LR = load + 予約フラグ、SC = フラグが立っていれば store して rd=0** でよい。AMO は MEM 段で「load → ALU (add/swap/xor/and/or/min/max/minu/maxu) → store」の 2〜3 サイクル RMW を stall 付きで実装 (~200 LUT)。AMO のミスアラインはトラップ。 |
| Zicntr / Zihpm | A | 上記 counter CSR。hpmcounter は 0 固定 RO。 |
| Zifencei | 済 | I-cache 追加後は I-cache 無効化に変える。 |

### 3.4 MMU (B)

| 機能 | 内容 / 見積 |
|---|---|
| satp | MODE (bit31) / ASID (0 固定 RO でよい) / PPN。 |
| アドレス変換 | M-mode かつ MPRV=0 → 恒等。S/U-mode で satp.MODE=1 → Sv32 変換。**MPRV=1 の M-mode load/store は MPP のモードで変換** (OpenSBI の unprivileged access が使う)。命令 fetch は MPRV の影響を受けない。 |
| TLB | 命令用・データ用それぞれ **4〜8 エントリ full-assoc** で十分 (~300〜500 LUT)。ヒット判定は VPN 20 bit + ページサイズ (4 MiB スーパーページの MegaPage 対応必須)。 |
| PTW (ページテーブルウォーカ) | 2 段 (satp.PPN → L1 → L0)。FSM がデータメモリポートを借りて PTE を読む。命令 TLB ミスと データ TLB ミスは同じ PTW を共有し、IF / MEM 段を stall。 |
| 権限チェック | V, R/W/X, U (SUM 考慮), MXR、A/D ビット。**A=0 または (store で D=0) は HW 更新せずページフォルトにする** (Svade 相当、Linux はこれを想定して fault handler で A/D を立てる)。これで PTW の書込パスが不要になる。 |
| ページフォルト | mcause 12 (fetch) / 13 (load) / 15 (store,AMO)、tval = 仮想アドレス。 |
| SFENCE.VMA | TLB 全消去 (rs1/rs2 は無視してよい)。satp 書込時も全消去。 |
| 見積 | TLB + PTW + チェック + 例外配線で **~800〜1200 LUT**。 |

---

## 4. メモリシステム

### 4.1 ターゲットボード変更: Tang Primer 20K + オンボード DDR3

**方針: Linux ターゲットは Tang Primer 20K (GW2A-LV18PG256C8/I7) に移し、
オンボードの DDR3 SDRAM (128 MB) を主記憶にする。** Tang Nano 9K は
現行構成 (bootrom + DVI + HUB75) のまま維持する。

理由:

- Tang Nano 9K は LUT 84% 使用済で Linux 向け拡張が入らない (§6)。
  Primer 20K は LUT4 20,736 / FF 15,552 / BSRAM 828 Kbit (46 ブロック) /
  DSP 48 で、ルート B まで載せても余裕がある。
- DDR3 128 MB は 8 MB PSRAM と違いメモリ量の心配が消え、buildroot の
  標準的な rootfs や glibc がそのまま使える。
- linux-on-litex-vexriscv が Tang Primer 20K + DDR3 を公式にサポートして
  いるので、DDR3 IP の設定値 / ピン / クロック構成の参考実装がある。
- Primer 20K Dock には HDMI と PMOD があり、DVI コンソールと HUB75 も
  後から載せ直せる。

DDR3 コントローラは **Gowin 純正 DDR3 Memory Interface IP** を使う
(GW2A-18 は edu ライセンス対象、IP Core Generator から生成)。自作 DDR3
PHY は GW2A の IOLOGIC/DQS 制御が絡み現実的でない。IP の特性:

- ユーザ側インタフェースは Xilinx MIG 風の **app_cmd / app_addr /
  app_wdf_data / app_rd_data** 系。データ幅は DDR3 x16 × BL8 = **128 bit
  /トランザクション**。
- クロック: DDR3 メモリクロック (例 400 MHz、PLL 生成) と、ユーザ側
  クロック (メモリクロック / 4 = 100 MHz 前後) を IP が要求する。
  **CPU コアは 100 MHz では回らない見込み** (現行 27 MHz 設計、GW2A でも
  50〜70 MHz が目安) なので、
  (a) CPU を IP のユーザクロックで動かせるようパイプラインを見直す、
  (b) CPU 側クロックとユーザクロックを **非同期 FIFO で CDC** する、
  (c) IP のユーザクロックを下げる (メモリクロックも下がる、DDR3 の
  下限 300 MHz 程度まで)、
  のいずれか。まずは (b) で切り離す方が確実で、コア側は今まで通り
  自分のクロックで検証できる。
- 初期化 (キャリブレーション) 完了 `init_calib_complete` が立つまで
  CPU リセットを保持する。

DDR3 が動くまでは既存の 8 KiB BSRAM でコア側の作業 (§8 ステップ 1〜3)
が進められるので、**DDR3 bring-up は独立した先行タスク**として、CPU を
含まない単体テスト (bootrom 相当のメモリテスト FSM、または BSRAM 版
コア + メモリテストプログラム) から始めるのがよい。

### 4.2 キャッシュ

**(2026-09-04 実施済)** `doc/cache.md` 参照: I-cache 8 KiB / D-cache 4 KiB
(write-through)、16 B ライン、`LineBusIf` (128 bit) + `LineArbiter` +
`LineToBusBridge`。以下は当初の検討メモ。

DDR3 は 1 アクセスあたりユーザクロックで十数サイクル + CDC で、CPU 側
から見ると数十サイクルになる。命令をすべて直接フェッチすると ~1 MIPS
程度に落ちるので、少なくとも:

- **I-cache**: direct-mapped 8〜16 KiB、**ライン 16 B = DDR3 の 1 バースト
  (128 bit)** に合わせる (BSRAM 数個、~300 LUT)。FENCE.I で全無効化。
- **D-cache**: write-through direct-mapped 4〜8 KiB、同じライン長 (~400
  LUT)。write は 1 深さの書込バッファで吸収。DDR3 側は 128 bit 単位の
  書込マスク (app_wdf_mask) があるので、バイト書込は RMW せずに
  マスク付き 1 バーストで済む。AMO/LR/SC はキャッシュ内 RMW。
- 最初は **I-cache のみ + D は非キャッシュ**でも起動は可能 (段階 §8)。
- Primer 20K なら BSRAM に余裕があるので、キャッシュサイズは後から
  パラメータで増やせる設計にしておく。

### 4.3 バス

**(2026-09 実施済)** 全モジュールを Veryl `interface BusIf`
(`src/bus_if.veryl`: valid/ready リクエスト + `rvalid` 読出応答、posted
write、outstanding 1) に統一した。Core の IF 段は `FetchUnit`
(`src/fetch_unit.veryl`) 経由で単一 outstanding の読出を発行し、MEM 段は
ロードを `rvalid` まで、ストアをハンドシェイクまで stall する。
`BusWaitInserter` でランダム back-pressure / 遅延を入れた riscv-tests
(`*_slowbus`) が全 pass。

残件:
- I/D 両キャッシュ + PTW が DDR3 の単一ユーザポートを共有するので
  アービタが要る (優先: D > PTW > I)。128 bit 幅のバースト単位で
  やり取りし、CDC FIFO の先で DDR3 IP のプロトコルに変換する。
- 現行 `DMemDecoder` は固定範囲比較なので、そのまま拡張可能。
- FPGA 側の追加物: `eda/targets/tangprimer20k/` (Make 設定 + ピン)、
  `project.tcl` の device を GW2A-18 に切替える別プロジェクト、DDR3 IP
  の生成物 (`ip/gowin_ddr3/`)、DDR3 用 PLL、`timing.sdc` の更新。

### 4.4 提案アドレスマップ

```
0x0000_0000 .. 0x0000_1FFF   bootrom (BSRAM 8 KiB、現行)          ※ リセットベクタ
0x0200_0000 .. 0x0200_FFFF   CLINT   (msip @+0, mtimecmp @+0x4000, mtime @+0xBFF8)
0x0C00_0000 .. 0x0FFF_FFFF   PLIC    (ルート B)
0x1000_0000 .. 0x1000_0FFF   UART    (16550 互換レジスタ、§5.2)
0xA000_0000 ..               既存ペリフェラル (GPIO/SysInfo/TextConsole/Hub75)
0x8000_0000 .. 0x87FF_FFFF   DDR3 128 MB (OpenSBI/Linux の標準的な配置)
```

CLINT/PLIC/UART は QEMU virt と同じ番地にしておくと Linux 側の DT や
既存資料を流用しやすい。`Core.START_ADDR` は既定で 0x8000_0000 なので
bootrom を PSRAM 先頭にコピーして飛ぶ形か、bootrom の BSRAM を
0x0000_0000 に残して `Top` 側で 0 に上書きするか (現行) のどちらか。

---

## 5. ペリフェラル

### 5.1 CLINT (A)

- `mtime` 64 bit フリーラン (SysInfo.CYCLE を 64 bit 化して流用可)、
  `mtimecmp` 64 bit、`msip` 1 bit。
- `mtime >= mtimecmp` → `mip.MTIP`、`msip` → `mip.MSIP`。
- Linux の clocksource/clockevent はこれだけで動く (nommu M-mode は直接
  MMIO、S-mode は SBI `set_timer` 経由)。
- timebase-frequency は DT に書く (27 MHz なら 27,000,000。1 MHz 程度に
  分周した方が 64 bit 比較のオーバーヘッドが減るが必須ではない)。
- 見積 ~150 LUT。

### 5.2 UART: 16550 互換化 (A)

現行の独自レジスタ (`+0 DATA / +4 STATUS`) では Linux に対応ドライバが
無い。**8250/16550 のサブセット**にレジスタを付け替えるのが最も安い:

```
+0  RBR (R) / THR (W)        +1  IER   +2  IIR (R) / FCR (W)
+3  LCR   +4  MCR   +5  LSR (bit0 DR, bit5 THRE, bit6 TEMT)   +6 MSR  +7 SCR
```

reg-shift=0 (バイト間隔 1) で `ns16550a` compatible。DR/THRE だけ本物なら
`earlycon=uart8250,mmio,0x10000000` と 8250 ドライバでコンソールが出る。
割込は IER/IIR を最低限実装 (RX データあり / TX 空)。PLIC が無い段階では
`irq` を DT から外して 8250 のポーリングモードで動かせる。

既存 bootrom / ユーザプログラム側 (`eda/cpu_riscv_veryl/src/sw/`) の
UART アクセスも合わせて書き換える (`+0 DATA` を THR/RBR 互換に残しておけば
書込側はそのままでも動く)。

### 5.3 PLIC (B)

- ソースは UART (1 本) + 予備数本、コンテキストは M/S 各 1。
- priority / pending / enable / threshold / claim-complete の最小実装
  (~150〜250 LUT)。
- ルート A では省略し、UART は 8250 のポーリングにする。

### 5.4 ブート媒体

- UART ローダ (現行) は 115200 bps だと 3 MB で **約 5 分**。FTDI は 3 Mbps
  まで出るのでボーレートを上げる (`UART_BAUD_DIV` パラメータ変更のみ)。
- Tang Primer 20K Dock の **microSD スロット** を SPI モードで使う SD
  ローダ (bootrom に FAT なしの生セクタ読みを追加) が実用的。SPI マスタは
  GPIO ビットバンでも可。カーネル + initramfs + DT を固定セクタに置く。
- Primer 20K のオンボード SPI Flash (32 Mbit = 4 MB) はビットストリームと
  共有で残り ~3 MB。nommu カーネル + 小さい initramfs なら入る。

---

## 6. FPGA リソース見積と結論

現行 Tang Nano 9K (DVI テキストコンソール + HUB75 込み): **LUT 7182/8640
(84%)、CLS 88%、BSRAM 14/26、rPLL 2/2 (DVI で使い切り)**。

移行先 Tang Primer 20K (GW2A-18): **LUT4 20,736 / FF 15,552 / BSRAM 46
ブロック (828 Kbit) / DSP 48 / PLL 4**。

追加分の概算 (LUT4):

| 追加 | 目安 |
|---|---|
| トラップ作り直し + M/U-mode + CSR 群 (A) | +500〜700 |
| M 拡張 (DSP mul + 逐次 div) | +300 |
| A 拡張 | +200 |
| CLINT + 16550 UART | +250 |
| DDR3 IP ユーザ側ブリッジ + CDC FIFO + アービタ (IP 本体は別途 ~1,000〜1,500) | +400〜600 |
| I-cache + D-cache | +600〜800 |
| S-mode CSR / 委譲 / SRET (B) | +300〜400 |
| Sv32 TLB + PTW (B) | +800〜1200 |
| PLIC (B) | +200 |
| **合計** | **A: +2,300〜2,850 / B: +3,600〜4,600 (+ DDR3 IP)** |

結論:

- **Tang Nano 9K では Linux 構成は載らない**。現行の DVI コンソール +
  HUB75 を外しても空きは LUT ~4,000 前後で、ルート A がぎりぎり、
  ルート B は不可能に近い。PSRAM IP の PLL が DVI 用 rPLL 2 個と競合する
  問題もある。
- **Tang Primer 20K なら、現行コア (~5,000 LUT と推定) + DDR3 IP +
  ルート B 拡張の合計 ~11,000〜12,000 LUT が 20,736 に収まる**。DVI と
  HUB75 を戻す余地も残る。
- Linux ターゲットは Veryl 側では別の `Top` (例: `TopLinux`)、EDA 側では
  `eda/targets/tangprimer20k/` + GW2A-18 用の別合成プロジェクトとして
  切り出す。`Core` 以下の共通モジュールは両ターゲットで共有する。
- `Core` 単体の現行 LUT 使用量は個別レポートが無く未確認。次に合成する
  ときに `Core` 単体を合成して基準値を取っておく。

---

## 7. ソフトウェア側

### ルート A (nommu, M-mode)

- toolchain: `riscv32-unknown-linux-gnu` (musl/uclibc) + elf2flt。
  buildroot の `BR2_riscv=y, BR2_RISCV_32=y, BR2_RISCV_ISA_RVM/RVA=y,
  BR2_RISCV_ISA_RVC (任意), MMU なし` 設定を使う。
- kernel: `CONFIG_ARCH_RV32I`, `CONFIG_MMU=n`, `CONFIG_RISCV_M_MODE=y`,
  `CONFIG_RISCV_SBI=n`, `CONFIG_SERIAL_8250(_CONSOLE)`, `CONFIG_RISCV_ISA_C`
  はコア C 拡張が既にあるので有効化可、`CONFIG_XIP_KERNEL=n`,
  `CONFIG_BLK_DEV_INITRD=y` (initramfs 組込)。
- DT: `cpus/cpu@0 { riscv,isa = "rv32imac"; }`, `clint@2000000
  { compatible = "sifive,clint0","riscv,clint0"; }`, `uart@10000000
  { compatible = "ns16550a"; reg-shift = <0>; clock-frequency = <27000000>; }`,
  `memory@80000000 { reg = <0x80000000 0x800000>; }`。
- 参考実装: mini-rv32ima (Linux 側の config と DT がそのまま流用できる)。

### ルート B (S-mode + MMU)

- ファームウェア: OpenSBI `fw_jump` (generic platform、FDT 渡し)。
  OpenSBI は PMP/menvcfg 等を **不正命令トラップで存在検出**するので
  §3.2 の未実装 CSR トラップが前提。動作が重ければ自作ミニ SBI
  (timer / console / ipi の 3 機能、~500 行) に置換可能。
- kernel: 通常の rv32 defconfig ベース (`CONFIG_MMU=y`,
  `CONFIG_RISCV_SBI=y`, `CONFIG_SERIAL_8250`, PLIC 有効)。
- rootfs: buildroot riscv32 (glibc/musl どちらでも)。

### 検証手段

**ISS 併用検証の方針 (2026-09-02 決定、詳細は `doc/iss_cosim.md`)**:
(a) まず Spike (`~/opt/spike`) の `--log-commits` と Core の retire トレース
(`COMMIT_TRACE`) を `tools/cosim_compare.py` で事後 diff する。
(b) Linux bring-up では Spike をライブラリとして Verilator ベンチに DPI-C
で組み込み lock-step 化する (Core の RVFI 風 retire ポートを利用、割込線と
mtime はベンチが両者へ注入)。(c) 回帰は riscv-arch-test / RISCOF
(Hazard3 の plugin を雛形に)。

- riscv-tests: `rv32mi-p-*` (現在 SKIP の illegal / ma_fetch / mcsr /
  sbreak / ma_addr 系を復活)、`rv32um-p-*`、`rv32ua-p-*`、ルート B では
  `rv32si-p-*` (csr / dirty / ma_fetch / sbreak / scall / wfi)。
  `tools/build_riscv_tests.sh` にカテゴリを追加する。
- riscv-arch-test (RVI 公式) の rv32i_m / privilege スイート。
- Verilator で **Linux ブート全体をシミュレーション**する。現行
  `sim_top.veryl` に PSRAM モデル (単純 RAM + 固定レイテンシ) と 16550 を
  足せば、実機前に数分〜十数分でバナーまで確認できる。
- Spike または mini-rv32ima とのコミットログ比較 (PC + regfile 書込) で
  発散点を特定する仕組みを早めに作っておくと、Linux デバッグの工数が
  桁で減る。

---

## 8. 推奨実装順序

各ステップは単独で `make verify` が通る状態を保ち、riscv-tests で回帰を
取る。**ステップ 0 (DDR3) はコアの変更と独立なので、ステップ 1〜3 と
並行して先に着手する。**

0. **Tang Primer 20K 移行 + DDR3 bring-up** (§4.1) — **シミュレーション
   まで実施済 (2026-09-05、`doc/ddr3_controller.md`)**: Gowin IP を使わない
   自作 `Ddr3Ctrl` + `TopDdr3`、DDR3 モデル上で Linux がシェルまで、
   Primer 20K 向け bitstream 生成済み。実機キャリブレーションが残件。
   - `eda/targets/tangprimer20k/` を追加し、まず現行 `Top` (BSRAM 8 KiB、
     DVI/HUB75 なし) を GW2A-18 で合成して bootrom + UART が動くことを確認。
   - Gowin DDR3 IP を生成し、CPU を介さないメモリテスト FSM
     (書込 → 読戻し → LED/UART 報告) で DDR3 と PLL / キャリブレーションを
     確認。
   - CDC FIFO + 128 bit ⇔ 32 bit ブリッジを作り、BSRAM 版コアの
     `DMemDecoder` に 0x8000_0000 として接続、ユーザプログラムから
     メモリテストを実行。ここで DDR3 経由の実効レイテンシを測る。
   - Verilator 用に DDR3 IP の**振舞モデル** (固定レイテンシ RAM +
     同じ app_* プロトコル) を用意し、以降のシミュレーションで使う。
1. **トラップ機構の作り直し** (§3.1, §3.2 の M/U 部分) — **実装済 (2026-09-02)**
   - 例外集約点を EX/MEM に置く、mepc/mcause/mtval を HW 設定、
     ECALL/EBREAK/不正命令/ミスアライン、MPP と U-mode、MRET 完全化、
     mhartid 等の RO CSR、WFI、cycle/instret。
   - `o_exit` を tohost 方式に置換し、riscv-tests の rv32mi SKIP を解除。
2. **M / A 拡張** → `rv32um-p-*` / `rv32ua-p-*` を追加して pass。 — **実装済
   (2026-09-03、`ENABLE_M` / `ENABLE_A` パラメータ、Nano 9K では無効)**
3. **CLINT + 16550 UART** → bootrom を 16550 に追随、タイマ割込を
   ユーザプログラムで確認。 — **実装済 (2026-09-03、`test_clint` /
   `test_bootloader` で検証)**
4. **バス ready + アービタ + I-cache** — **キャッシュ / アービタ / ライン
   バスは実装済 (2026-09-04、`doc/cache.md`)**。残りは DDR3 コントローラ
   (別ブランチ `ddr3-controller`、Gowin IP 不使用で自作) を `LineBusIf`
   slave として接続し、bootrom から DDR3 へのロード/実行テスト、合成して
   LUT 使用量を計測。
5. **nommu Linux 起動 (ルート A 達成)** → Verilator で先にブート、
   その後実機。ここでシェルが出れば「最低限 Linux が動く」は達成。
6. **S-mode / 委譲 / SRET** → `rv32si-p-*`。 — **実装済 (2026-09-03、
   `ENABLE_S`、rv32si の dirty 以外 pass)**
7. **Sv32 TLB + PTW + ページフォルト + SFENCE.VMA** → `rv32si-p-dirty`、
   OpenSBI + MMU Linux。 — **MMU は実装済 (2026-09-03、`src/mmu.veryl`、
   dirty + `test_mmu` pass)。OpenSBI/Linux はステップ 0 の後。**
8. **PLIC** → UART 割込駆動化。 — **実装済 (2026-09-03、`test_plic`)**
9. 余力があれば D-cache、DVI コンソール / HUB75 の Primer 20K への移植。

ステップ 1〜3 は既存 8 KiB BSRAM のまま (Nano 9K でも Primer 20K でも)
実機確認できるので、DDR3 bring-up (ステップ 0) と並行して進められる。
