# riscv-veryl

[Veryl](https://veryl-lang.org/) で書いた RV32IMAC (+ Zicsr、M/S/U、Sv32 MMU)
CPU コアと SoC。Tang Primer 20K 上で自作 DDR3 コントローラ・microSD・
Ethernet を使って OpenSBI + Linux 5.15 が起動する。Tang Nano 9K 向けの
小構成 (RV32IC、DVI テキストコンソール、HUB75) もある。

An RV32IMAC (+ Zicsr, M/S/U, Sv32 MMU) CPU core and SoC written in
[Veryl](https://veryl-lang.org/). Boots OpenSBI + Linux 5.15 on the Tang
Primer 20K with an in-house DDR3 controller, microSD and Ethernet; a small
RV32IC configuration (DVI text console, HUB75) targets the Tang Nano 9K.

## 手順書 / Guides

- **[Tang Primer 20K で動かす手順 / Running on the Tang Primer 20K](doc/tangprimer20k.md)**
  (日本語 + English): 合成、書き込み、UART ローダ、microSD / Ethernet からの
  Linux 起動、トラブルシューティング
- [Linux シミュレーション](doc/linux_sim.md) — Verilator で OpenSBI + Linux を起動する (Buildroot 設定の要点も)
- [Spike + RTL 周辺シミュレーション](doc/spike_periph_sim.md) — Linux + ドライバの試験を 82 秒で回す
- [Ethernet MAC と Linux ドライバ](doc/ethernet.md)、[DDR3 コントローラ](doc/ddr3_controller.md)、
  [SD ブート](doc/sd_boot.md)、[キャッシュ](doc/cache.md)、[ISS 突き合わせ](doc/iss_cosim.md)

## 開発 / Development

```sh
cp local.mk.example local.mk   # ツールチェーンのパスを設定 / set toolchain paths
make verify                    # check + build + test (Verilator)
make riscv-tests-test          # riscv-tests
make cosim-all                 # Spike とのコミットトレース突き合わせ / commit-trace comparison against Spike
```

構成やモジュール毎の説明は [CLAUDE.md](CLAUDE.md) (日本語) を参照。
See [CLAUDE.md](CLAUDE.md) (Japanese) for the project layout and per-module notes.
