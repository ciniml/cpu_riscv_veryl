# Chisel 実装解析: seccamp_riscv_cpu

解析対象: `../seccamp_riscv_cpu/cpu_design/src/main/scala/`

---

## 1. 概要

| 項目 | 内容 |
|------|------|
| ISA | RV32I + Zicsr (+ 実験的ベクタ拡張 V の一部) |
| パイプライン | 5 段 (IF / ID / EX / MEM / WB) |
| データ幅 | 32 bit |
| リセット開始アドレス | `0x80000000` (SimTop) / `0x00000000` (Top) |
| 特権モード | Machine モード (M-mode) のみ |

---

## 2. モジュール構成

```
Top (cpu/Top.scala)
├── Core               (cpu/Core.scala)        -- パイプライン本体
├── DMemDecoder        (cpu/Decoder.scala)      -- データメモリアドレスデコーダ
├── Memory             (cpu/Memory.scala)       -- 命令/データ兼用 SRAM
└── Gpio               (cpu/Gpio.scala)         -- GPIO レジスタ

SimTop (cpu/SimTop.scala)                       -- シミュレーション用トップ
├── Core
└── Memory (dmem 直結、デコーダなし)

GpioArray             (cpu/Gpio.scala)          -- 複数 GPIO ポート管理
IORegister            (cpu/IORegister.scala)    -- 汎用 IO レジスタ
```

### 2.1 Core のポート一覧

| ポート名 | 方向 | 幅 | 説明 |
|----------|------|----|------|
| `imem` | Flipped ImemPortIo | — | 命令メモリインタフェース |
| `dmem` | Flipped DmemPortIo | — | データメモリインタフェース |
| `gpio_out` | Output | 32 | カスタム CSR 経由 GPIO |
| `interrupt_in` | Input | 1 | 外部割り込み (MEIP) |
| `success` | Output | 1 | テスト成功検出 |
| `exit` | Output | 1 | ECALL 検出 |
| `debug_pc` | Output | 32 | デバッグ用 PC |
| `debug_if_inst` | Output | 32 | デバッグ用 IF 命令 |

### 2.2 メモリインタフェース

```
ImemPortIo
  addr   : Input  [31:0]
  inst   : Output [31:0]
  valid  : Output  -- 1 サイクルレイテンシのため次サイクルで valid

DmemPortIo
  addr   : Input  [31:0]
  ren    : Input
  rvalid : Output  -- データ有効フラグ (1サイクルレイテンシ)
  rdata  : Output [31:0]
  wen    : Input
  wstrb  : Input  [3:0]
  wdata  : Input  [31:0]
```

---

## 3. パイプライン詳細

### 3.1 ステージ間レジスタ

| 境界 | レジスタ名プレフィックス |
|------|------------------------|
| IF → ID | `id_reg_*` |
| ID → EX | `exe_reg_*` |
| EX → MEM | `mem_reg_*` |
| MEM → WB | `wb_reg_*` |

### 3.2 ハザード処理

#### データハザード (Stall)
- EX ステージへのロード結果を ID がまだ読む場合にのみストール
- `exe_reg_rf_wen == REN_S` かつ `rs1/rs2_addr == exe_reg_wb_addr` のとき 1 サイクルストール
- MEM→ID / WB→ID の 2 段フォワーディングで残りをカバー

```
stall_flg = id_rs1_data_hazard || id_rs2_data_hazard || mem_stall_flg
```

#### 制御ハザード (Flush)
- 分岐成立 (`exe_br_flg`) または JAL/JALR (`exe_jmp_flg`) で IF と ID をフラッシュ (BUBBLE 挿入)
- ストールと分岐が同時の場合は**分岐優先**

#### メモリストール
- `io.dmem.ren && !io.dmem.rvalid` のときパイプライン全体停止

### 3.3 フォワーディング

| ソース | 対象 | 条件 |
|--------|------|------|
| MEM → ID | rs1_data, rs2_data | `mem_reg_wb_addr == id_rs1/rs2_addr && mem_reg_rf_wen == REN_S` |
| WB → ID | rs1_data, rs2_data | `wb_reg_wb_addr == id_rs1/rs2_addr && wb_reg_rf_wen == REN_S` |

---

## 4. デコーダ (ID ステージ)

`ListLookup` による制御信号テーブル。出力フィールド:

| フィールド | 幅 | 説明 |
|------------|-----|------|
| `exe_fun` | 5 | ALU 演算 / 分岐種別 |
| `op1_sel` | 2 | オペランド 1 選択 (RS1 / PC / IMZ / X) |
| `op2_sel` | 3 | オペランド 2 選択 (RS2 / IMI / IMS / IMJ / IMU / X) |
| `mem_wen` | 2 | メモリ書き込み有効 (X / S / V) |
| `rf_wen`  | 2 | レジスタファイル書き込み有効 |
| `wb_sel`  | 3 | ライトバックデータ選択 (ALU / MEM / PC+4 / CSR) |
| `csr_cmd` | 3 | CSR 操作 (X / W / S / C / E) |
| `mem_w`   | 3 | メモリ幅 (W / H / B / HU / BU) |

### 4.1 対応命令一覧 (RV32I + Zicsr)

- **Load/Store**: LB, LBU, LH, LHU, LW, SB, SH, SW
- **算術**: ADD, ADDI, SUB, LUI, AUIPC
- **論理**: AND, OR, XOR, ANDI, ORI, XORI
- **シフト**: SLL, SRL, SRA, SLLI, SRLI, SRAI
- **比較**: SLT, SLTU, SLTI, SLTIU
- **分岐**: BEQ, BNE, BLT, BGE, BLTU, BGEU
- **ジャンプ**: JAL, JALR
- **CSR**: CSRRW, CSRRWI, CSRRS, CSRRSI, CSRRC, CSRRCI
- **システム**: ECALL, MRET

---

## 5. ALU

`MuxCase` による演算選択。実装演算:

| 定数 | 演算 |
|------|------|
| `ALU_ADD` | `op1 + op2` |
| `ALU_SUB` | `op1 - op2` |
| `ALU_AND/OR/XOR` | ビット演算 |
| `ALU_SLL/SRL` | 論理シフト |
| `ALU_SRA` | 算術右シフト |
| `ALU_SLT/SLTU` | 符号付き/無符号比較 |
| `ALU_JALR` | `(op1 + op2) & ~1` |
| `ALU_COPY1` | `op1` (CSR 用) |
| `BR_BEQ/BNE/BLT/BGE/BLTU/BGEU` | 分岐条件 |

---

## 6. CSR

### 6.1 実装 CSR 一覧

| アドレス | 名前 | 説明 |
|----------|------|------|
| `0x300` | mstatus | 機械モードステータス |
| `0x301` | misa | ISA (読み出し 0) |
| `0x304` | mie | 割り込み有効化 |
| `0x305` | mtvec | トラップベクタ (Direct / Vectored) |
| `0x310` | mstatush | mstatus 上位 32 bit |
| `0x340` | mscratch | スクラッチレジスタ |
| `0x341` | mepc | 例外 PC |
| `0x342` | mcause | 例外原因 |
| `0x343` | mtval | トラップ値 |
| `0x344` | mip | 割り込み保留 (meip は外部入力に配線) |
| `0x7c0` | custom_gpio | カスタム GPIO 出力レジスタ |

### 6.2 割り込みハンドリング

1. ID ステージで `mip & mie & mstatus.mie` が真のとき `id_has_pending_interrupt = true`
2. EX ステージで `exe_reg_has_pending_interrupt` が立っていれば:
   - `exe_br_flg = true` → パイプラインフラッシュ
   - `exe_br_target = id_exception_target` (mtvec によるジャンプ先)
   - `csr_mepc = exe_reg_pc`, `csr_mcause` を設定, `mstatus.mie = false`
3. MRET: `mstatus.mie = mstatus.mpie`, PC = mepc

---

## 7. メモリサブシステム

### DualPortMemory
- バイト幅 (8bit) × 4 バンクで 32bit ポート 2 つ (imem / dmem) を実現
- FPGA ターゲットでは `GowinDualPortMemory` (Gowin DPB プリミティブ)
- シミュレーションでは `DualPortMemory` (`SyncReadMem` ベース)
- 1 サイクル読み出しレイテンシ → `valid` / `rvalid` ハンドシェイク

### DMemDecoder
- アドレスレンジのリストを受け取り、複数のターゲットにルーティング
- `top` では `[0x00000000, 8KB)` → Memory, `[0xA0000000, 64B)` → GPIO

---

## 8. 周辺機器

| モジュール | 機能 |
|-----------|------|
| `Gpio` | 32bit 出力レジスタ 1 本、wstrb によるバイトマスク書き込み |
| `GpioArray` | 複数 GPIO ポート + 入力レジスタ |
| `IORegister` | 任意個数のマスク付き入出力レジスタ |
