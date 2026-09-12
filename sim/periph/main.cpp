// Spike-driven system simulation: Spike's processor_t runs the software
// (OpenSBI + Linux + drivers) with its own DRAM; every MMIO access goes to
// the Verilated peripheral island (SimPeriph, tb_periph.sv) as one bus
// transaction, and the RTL's interrupt lines / mtime are fed back to Spike.
// See doc/spike_periph_sim.md.
//
//   Vtb_periph +load=<file>@<hexaddr> [+load=...] +pc=<hexaddr> +a1=<hexaddr>
//              [+max_insns=<n>] [+quiet_cycles=<n>] [+ratio=<rtl cycles per insn>]
//              [+input=<file>] [+input_after=<str>] [+input_prompt=<str>] [+input_gap=<cycles>]
//              [+isa=<str>] [+log=<spike commit log>] [+stop=<str>]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <string>
#include <vector>
#include <map>
#include <deque>
#include <chrono>
#include <iostream>

#include "verilated.h"
#include "Vtb_periph.h"

#include "riscv/cfg.h"
#include "riscv/devices.h"
#include "riscv/simif.h"
#include "riscv/processor.h"
#include "riscv/mmu.h"
#include "riscv/csrs.h"
#include "riscv/encoding.h"

namespace {

Vtb_periph* top = nullptr;
uint64_t    rtl_cycles = 0;
uint64_t    last_uart_cycle = 0;
int         eth_phase = 0;         // eth_clk toggles every other clk edge (as tb_linux)
const int   BAUD_DIV = 8;          // must match tb_periph's UART_BAUD_DIV

// ---- console input (same knobs as tb_linux) ----
std::deque<uint8_t> input_bytes;
std::string input_after, input_prompt, stop_str;
bool     input_armed = true, prompt_wait = false, use_prompt = false;
uint64_t input_gap = 20000, next_send = 0;
std::string out_tail;
int  tx_bit = -1;          // -1 idle; otherwise bit index 0..9 (start, 8 data, stop)
int  tx_div = 0;
uint8_t tx_cur = 0;
bool stop_seen = false;

void console_out(uint8_t b) {
    fputc(b, stdout);
    last_uart_cycle = rtl_cycles;
    if (!input_armed || prompt_wait || !stop_str.empty()) {
        out_tail.push_back((char)b);
        if (out_tail.size() > 64) out_tail.erase(0, out_tail.size() - 64);
        auto ends_with = [&](const std::string& s) {
            return !s.empty() && out_tail.size() >= s.size() && out_tail.compare(out_tail.size() - s.size(), s.size(), s) == 0;
        };
        if (!input_armed && ends_with(input_after)) { input_armed = true; fprintf(stderr, "\n[periph] input trigger \"%s\" at cycle %llu\n", input_after.c_str(), (unsigned long long)rtl_cycles); }
        if (prompt_wait && ends_with(input_prompt)) prompt_wait = false;
        if (ends_with(stop_str)) stop_seen = true;
    }
}

// one RTL clock cycle (posedge + negedge), with the console taps
void tick() {
    // UART RX bit-bang
    if (tx_bit >= 0) {
        if (tx_div == 0) {
            uint8_t v;
            if (tx_bit == 0) v = 0;
            else if (tx_bit <= 8) v = (tx_cur >> (tx_bit - 1)) & 1;
            else v = 1;
            top->uart_rx = v;
        }
        if (++tx_div == BAUD_DIV) { tx_div = 0; if (++tx_bit == 10) { tx_bit = -1; top->uart_rx = 1; } }
    } else if (input_armed && !prompt_wait && !input_bytes.empty() && rtl_cycles >= next_send) {
        tx_cur = input_bytes.front(); input_bytes.pop_front();
        tx_bit = 0; tx_div = 0;
        next_send = rtl_cycles + input_gap;
        if (use_prompt && tx_cur == '\n') { out_tail.clear(); prompt_wait = true; }
    }
    top->clk = 1;
    if (++eth_phase == 2) { eth_phase = 0; top->eth_clk = !top->eth_clk; }
    top->eval();
    if (top->uart_push) console_out(top->uart_byte);
    top->clk = 0;
    top->eval();
    rtl_cycles++;
}

// one bus transaction on the peripheral island
uint32_t bus_xfer(uint32_t addr, bool we, uint32_t wdata, uint8_t wstrb) {
    top->bus_valid = 1; top->bus_we = we; top->bus_addr = addr; top->bus_wdata = wdata; top->bus_wstrb = wstrb;
    top->eval();
    int guard = 0;
    while (!top->bus_ready) { tick(); if (++guard > 100000) { fprintf(stderr, "[periph] bus never ready at %08x\n", addr); exit(2); } }
    tick();                              // handshake cycle
    top->bus_valid = 0; top->eval();
    if (we) return 0;
    guard = 0;
    while (!top->bus_rvalid) { tick(); if (++guard > 100000) { fprintf(stderr, "[periph] no rvalid for %08x\n", addr); exit(2); } }
    uint32_t d = top->bus_rdata;
    tick();
    return d;
}

class periph_sim_t : public simif_t {
public:
    periph_sim_t(reg_t base, reg_t size) : base_(base), size_(size), mem_(size) {}
    char* addr_to_mem(reg_t paddr) override {
        if (paddr >= base_ && paddr - base_ < size_) return mem_.contents(paddr - base_);
        return nullptr;
    }
    bool mmio_load(reg_t paddr, size_t len, uint8_t* bytes) override {
        if (len > 4 || (paddr & (len - 1))) return false;
        // the byte address goes on the bus as the CPU would issue it (the UART
        // decodes addr[2:0] and replicates the byte on all lanes); data lanes by offset
        uint32_t w = bus_xfer((uint32_t)paddr, false, 0, 0);
        uint32_t off = paddr & 3;
        for (size_t i = 0; i < len; i++) bytes[i] = (w >> (8 * (off + i))) & 0xFF;
        n_mmio++;
        return true;
    }
    bool mmio_store(reg_t paddr, size_t len, const uint8_t* bytes) override {
        if (len > 4 || (paddr & (len - 1))) return false;
        uint32_t off = paddr & 3, w = 0; uint8_t strb = 0;
        for (size_t i = 0; i < len; i++) { w |= (uint32_t)bytes[i] << (8 * (off + i)); strb |= 1 << (off + i); }
        bus_xfer((uint32_t)paddr, true, w, strb);
        n_mmio++;
        return true;
    }
    void proc_reset(unsigned) override {}
    const cfg_t& get_cfg() const override { return *cfg_; }
    const std::map<size_t, processor_t*>& get_harts() const override { return harts_; }
    const char* get_symbol(uint64_t) override { return nullptr; }
    void set_cfg(const cfg_t* c) { cfg_ = c; }
    void add_hart(processor_t* p) { harts_[0] = p; }
    mem_t& mem() { return mem_; }
    uint64_t n_mmio = 0;
private:
    reg_t base_, size_;
    mem_t mem_;
    const cfg_t* cfg_ = nullptr;
    std::map<size_t, processor_t*> harts_;
};

std::string plusarg(int argc, char** argv, const char* key, const char* def = "") {
    std::string k = std::string("+") + key + "=";
    for (int i = 1; i < argc; i++) if (!strncmp(argv[i], k.c_str(), k.size())) return argv[i] + k.size();
    return def;
}

} // namespace

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    top = new Vtb_periph;

    const reg_t mem_base = 0x80000000u, mem_size = 128u << 20;
    periph_sim_t sim(mem_base, mem_size);
    cfg_t cfg;
    std::string isa = plusarg(argc, argv, "isa", "rv32imac_zicsr_zifencei_zicntr");
    cfg.isa = strdup(isa.c_str());
    cfg.priv = "MSU";
    cfg.pmpregions = 0;
    cfg.mem_layout.clear();
    cfg.mem_layout.push_back(mem_cfg_t(mem_base, mem_size));
    cfg.hartids = {0};
    cfg.trigger_count = 0;
    reg_t pc = strtoull(plusarg(argc, argv, "pc", "80000000").c_str(), nullptr, 16);
    reg_t a1 = strtoull(plusarg(argc, argv, "a1", "83f80000").c_str(), nullptr, 16);
    cfg.start_pc.set_global(pc);
    sim.set_cfg(&cfg);

    // images
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "+load=", 6)) continue;
        std::string spec = argv[i] + 6;
        auto at = spec.rfind('@');
        if (at == std::string::npos) { fprintf(stderr, "[periph] +load needs <file>@<hexaddr>\n"); return 1; }
        std::string path = spec.substr(0, at);
        reg_t addr = strtoull(spec.c_str() + at + 1, nullptr, 16);
        FILE* f = fopen(path.c_str(), "rb");
        if (!f) { perror(path.c_str()); return 1; }
        std::vector<uint8_t> buf(1 << 20); size_t n, total = 0;
        while ((n = fread(buf.data(), 1, buf.size(), f)) > 0) {
            if (!sim.mem().store(addr + total - mem_base, n, buf.data())) { fprintf(stderr, "[periph] load outside DRAM\n"); return 1; }
            total += n;
        }
        fclose(f);
        fprintf(stderr, "[periph] loaded %s at %08llx (%zu bytes)\n", path.c_str(), (unsigned long long)addr, total);
    }

    std::string log_path = plusarg(argc, argv, "log");
    FILE* log = fopen(log_path.empty() ? "/dev/null" : log_path.c_str(), "w");
    processor_t proc(isa.c_str(), "MSU", &cfg, &sim, 0, false, log, std::cerr);
    sim.add_hart(&proc);
    bool log_on = false;
    if (!log_path.empty() && !strstr(argv[0], "never")) { /* enabled at log_from (default: from the start when +log is given) */ }
    proc.set_max_vaddr_bits(32);
    proc.reset();
    state_t* st = proc.get_state();
    st->pc = pc;
    st->XPR.write(10, 0);
    st->XPR.write(11, a1);

    // console input
    std::string input = plusarg(argc, argv, "input");
    if (!input.empty()) {
        FILE* f = fopen(input.c_str(), "rb");
        if (f) { int c; while ((c = fgetc(f)) != EOF) input_bytes.push_back((uint8_t)c); fclose(f); }
    }
    input_after  = plusarg(argc, argv, "input_after");
    input_prompt = plusarg(argc, argv, "input_prompt");
    stop_str     = plusarg(argc, argv, "stop");
    use_prompt   = !input_prompt.empty();
    input_armed  = input_after.empty();
    input_gap    = strtoull(plusarg(argc, argv, "input_gap", "20000").c_str(), nullptr, 10);
    uint64_t max_insns    = strtoull(plusarg(argc, argv, "max_insns", "0").c_str(), nullptr, 10);
    uint64_t log_from     = strtoull(plusarg(argc, argv, "log_from", "0").c_str(), nullptr, 10);  // enable the commit log from this insn count
    uint64_t quiet_cycles = strtoull(plusarg(argc, argv, "quiet_cycles", "0").c_str(), nullptr, 10);
    int      ratio        = atoi(plusarg(argc, argv, "ratio", "1").c_str());
    const int BATCH = 32;

    // reset the RTL
    top->rst = 1; top->clk = 0; top->eth_clk = 0; top->uart_rx = 1; top->bus_valid = 0;
    for (int i = 0; i < 16; i++) tick();
    top->rst = 0; top->eval();
    for (int i = 0; i < 4; i++) tick();

    if (!log_path.empty() && log_from == 0) { proc.enable_log_commits(); log_on = true; }
    fprintf(stderr, "[periph] spike pc=%08llx a1=%08llx isa=%s ratio=%d\n", (unsigned long long)pc, (unsigned long long)a1, isa.c_str(), ratio);
    auto t0 = std::chrono::steady_clock::now();
    uint64_t insns = 0, n_batches = 0, n_seip = 0, n_meip = 0;
    const reg_t irq_mask = MIP_MSIP | MIP_MTIP | MIP_MEIP | MIP_SEIP;
    while (true) {
        // interrupt lines and time from the RTL
        reg_t bits = (top->msip ? MIP_MSIP : 0) | (top->mtip ? MIP_MTIP : 0) | (top->meip ? MIP_MEIP : 0) | (top->seip ? MIP_SEIP : 0);
        st->mip->backdoor_write_with_mask(irq_mask, bits);
        // Spike keeps a software-writable SEIP (mvip.SEIP, ORed into mip on
        // read). A CSRRS/CSRRC on mip/sip while the external SEIP is high
        // (OpenSBI's `csr_set(mip, STIP)`) writes the ORed value back into it
        // and the interrupt sticks forever (the RTL had the same bug, fixed
        // in CsrUnit). Software never sets SEIP on purpose: keep it clear.
        st->mvip->write_with_mask(MIP_SEIP, 0);
        n_batches++; if (top->seip) n_seip++; if (top->meip) n_meip++;
        st->time->sync((reg_t)top->mtime);
        if (log_from && insns >= log_from && !log_on) { proc.enable_log_commits(); log_on = true; fprintf(stderr, "[periph] commit log on at %llu insns\n", (unsigned long long)insns); }
        proc.step(BATCH);
        insns += BATCH;
        for (int i = 0; i < BATCH * ratio; i++) tick();
        if (max_insns && insns >= max_insns) { fprintf(stderr, "\n[periph] max_insns reached (pc=%08llx)\n", (unsigned long long)st->pc); break; }
        if (quiet_cycles && rtl_cycles - last_uart_cycle > quiet_cycles) {
            fprintf(stderr, "\n[periph] no UART output for %llu cycles (pc=%08llx)\n", (unsigned long long)quiet_cycles, (unsigned long long)st->pc);
            fprintf(stderr, "[periph] rtl irq msip=%d mtip=%d meip=%d seip=%d mtime=%llu | spike mip=%08llx mie=%08llx mstatus=%08llx in_wfi=%d prv=%d\n",
                    top->msip, top->mtip, top->meip, top->seip, (unsigned long long)top->mtime,
                    (unsigned long long)st->mip->read(), (unsigned long long)st->mie->read(), (unsigned long long)st->mstatus->read(),
                    (int)proc.is_waiting_for_interrupt(), (int)st->prv);
            fprintf(stderr, "[periph] scause=%08llx sepc=%08llx stval=%08llx stvec=%08llx satp=%08llx sp=%08llx tp=%08llx sscratch=%08llx\n",
                    (unsigned long long)st->scause->read(), (unsigned long long)st->sepc->read(), (unsigned long long)st->stval->read(),
                    (unsigned long long)st->stvec->read(), (unsigned long long)st->satp->read(),
                    (unsigned long long)st->XPR[2], (unsigned long long)st->XPR[4], (unsigned long long)st->csrmap[CSR_SSCRATCH]->read());
            fprintf(stderr, "[periph] plic: prio1=%08x prio2=%08x pending=%08x en_m=%08x en_s=%08x thr_m=%08x thr_s=%08x | uart iir=%02x lsr=%02x ier=%02x | eth irq=%08x rx_status=%08x\n",
                    bus_xfer(0x0c000004, false, 0, 0), bus_xfer(0x0c000008, false, 0, 0), bus_xfer(0x0c001000, false, 0, 0),
                    bus_xfer(0x0c002000, false, 0, 0), bus_xfer(0x0c002080, false, 0, 0), bus_xfer(0x0c200000, false, 0, 0), bus_xfer(0x0c201000, false, 0, 0),
                    bus_xfer(0xa0001002, false, 0, 0) & 0xff, (bus_xfer(0xa0001005, false, 0, 0) >> 8) & 0xff, (bus_xfer(0xa0001001, false, 0, 0) >> 8) & 0xff,
                    bus_xfer(0xa000901c, false, 0, 0), bus_xfer(0xa000900c, false, 0, 0));
            fprintf(stderr, "[periph] seip batches=%llu meip batches=%llu of %llu\n", (unsigned long long)n_seip, (unsigned long long)n_meip, (unsigned long long)n_batches);
            break;
        }
        if (stop_seen) { fprintf(stderr, "\n[periph] stop string seen\n"); break; }
    }
    auto dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    fprintf(stderr, "[periph] %llu insns, %llu rtl cycles, %llu mmio, %.1f s (%.2f Minsn/s), host rx frames %d bad %d\n",
            (unsigned long long)insns, (unsigned long long)rtl_cycles, (unsigned long long)sim.n_mmio, dt, insns / dt / 1e6,
            top->host_rx_frames, top->host_rx_bad);
    top->final();
    delete top;
    return 0;
}
