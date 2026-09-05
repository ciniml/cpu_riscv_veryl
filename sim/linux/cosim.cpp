// Spike lock-step co-simulation for tb_linux (DPI-C side).
//
// One Spike `processor_t` runs in the same process as the Verilator model.
// The testbench calls
//
//   cosim_retire(...)  once per instruction the RTL retires (WB stage)
//   cosim_trap(...)    once per trap the RTL takes (MEM stage)
//
// and each call steps Spike by exactly one instruction / trap, comparing
// pc, privilege, the rd write, memory accesses and (for traps) cause /
// tval / epc / target. Spike sees the same RAM image; MMIO is not
// modelled on the Spike side: loads from outside RAM return 0 and the rd
// value is then mirrored from the RTL (the RTL is the reference for
// device state, as it is for the counters / IDs / mip: "implementation
// defined" CSR reads are also mirrored).
//
// Interrupts are driven purely by the RTL: Spike's mip is cleared before
// every normal retire so it never takes an interrupt on its own, and set
// to the RTL's cause bit right before stepping an interrupt trap.
//
// Return value of the DPI functions: 0 = ok, 1 = mismatch (the tb stops).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include <deque>
#include <iostream>

#include "svdpi.h"

#include "riscv/cfg.h"
#include "riscv/devices.h"
#include "riscv/simif.h"
#include "riscv/processor.h"
#include "riscv/mmu.h"
#include "riscv/csrs.h"
#include "riscv/encoding.h"

namespace {

class cosim_sim_t : public simif_t {
public:
    cosim_sim_t(reg_t base, reg_t size) : base_(base), size_(size), mem_(size) {}

    char* addr_to_mem(reg_t paddr) override {
        if (paddr >= base_ && paddr - base_ < size_) return mem_.contents(paddr - base_);
        return nullptr;
    }
    bool mmio_load(reg_t paddr, size_t len, uint8_t* bytes) override {
        memset(bytes, 0, len);
        mmio_load_seen = true;
        last_mmio_addr = paddr;
        return true;
    }
    bool mmio_store(reg_t, size_t, const uint8_t*) override { return true; }
    void proc_reset(unsigned) override {}
    const cfg_t& get_cfg() const override { return *cfg_; }
    const std::map<size_t, processor_t*>& get_harts() const override { return harts_; }
    const char* get_symbol(uint64_t) override { return nullptr; }

    void set_cfg(const cfg_t* c) { cfg_ = c; }
    void add_hart(processor_t* p) { harts_[0] = p; }
    mem_t& mem() { return mem_; }
    reg_t base() const { return base_; }

    bool  mmio_load_seen = false;
    reg_t last_mmio_addr = 0;

private:
    reg_t base_, size_;
    mem_t mem_;
    const cfg_t* cfg_ = nullptr;
    std::map<size_t, processor_t*> harts_;
};

cosim_sim_t* g_sim = nullptr;
cfg_t*       g_cfg = nullptr;
processor_t* g_proc = nullptr;
FILE*        g_log = nullptr;
int          g_verbose = 0;

uint64_t n_retire = 0, n_trap = 0, n_override_csr = 0, n_override_mmio = 0, n_csr_warn = 0;

struct hist_t { uint32_t pc, inst; uint8_t priv; bool trap; uint32_t cause; };
std::deque<hist_t> g_hist;
void push_hist(uint32_t pc, uint32_t inst, int priv, bool trap, uint32_t cause) {
    g_hist.push_back({pc, inst, (uint8_t)priv, trap, cause});
    if (g_hist.size() > 16) g_hist.pop_front();
}

void dump_context() {
    fprintf(stderr, "[cosim] last RTL events (oldest first):\n");
    for (auto& h : g_hist) {
        if (h.trap) fprintf(stderr, "[cosim]   %d %08x (%08x) trap %08x\n", h.priv, h.pc, h.inst, h.cause);
        else        fprintf(stderr, "[cosim]   %d %08x (%08x)\n", h.priv, h.pc, h.inst);
    }
    state_t* s = g_proc->get_state();
    fprintf(stderr, "[cosim] spike: pc=%08x prv=%d mstatus=%08x mie=%08x mip=%08x mcause=%08x scause=%08x satp=%08x\n",
            (uint32_t)s->pc, (int)s->prv, (uint32_t)s->mstatus->read(), (uint32_t)s->mie->read(),
            (uint32_t)s->mip->read(), (uint32_t)s->mcause->read(), (uint32_t)s->scause->read(),
            (uint32_t)s->satp->read());
    fprintf(stderr, "[cosim] retired=%llu traps=%llu csr_overrides=%llu mmio_overrides=%llu csr_write_warnings=%llu\n",
            (unsigned long long)n_retire, (unsigned long long)n_trap, (unsigned long long)n_override_csr,
            (unsigned long long)n_override_mmio, (unsigned long long)n_csr_warn);
}

int fail(const char* what, uint32_t rtl_pc) {
    fprintf(stderr, "\n[cosim] MISMATCH at RTL pc=%08x (retired=%llu): %s\n", rtl_pc,
            (unsigned long long)n_retire, what);
    dump_context();
    fflush(stderr);
    return 1;
}

// CSRs whose read value is implementation defined (or device state): the
// RTL value is written into Spike's rd instead of being compared.
bool csr_read_is_impl_defined(uint32_t addr) {
    if (addr >= 0xC00 && addr <= 0xC1F) return true; // cycle/time/instret/hpmcounterN
    if (addr >= 0xC80 && addr <= 0xC9F) return true; // ...h
    if (addr >= 0xB00 && addr <= 0xB1F) return true; // mcycle/minstret/mhpmcounterN
    if (addr >= 0xB80 && addr <= 0xB9F) return true; // ...h
    if (addr >= 0xF11 && addr <= 0xF15) return true; // mvendorid/marchid/mimpid/mhartid/mconfigptr
    switch (addr) {
    case CSR_MIP: case CSR_SIP:
    case CSR_TSELECT: case CSR_TDATA1: case CSR_TDATA2: case CSR_TDATA3: case CSR_TINFO:
        return true;
    default:
        return false;
    }
}

// CSR writes whose logged value legitimately differs (mip/sip: hardware
// bits; counters: free-running).
bool csr_write_is_lenient(uint32_t addr) {
    // sstatus/sie/sip are logged by Spike under mstatus/mie/mip.
    return csr_read_is_impl_defined(addr) || addr == CSR_SSTATUS || addr == CSR_SIE;
}

bool insn_is_csr(uint32_t inst) {
    return (inst & 0x7f) == 0x73 && ((inst >> 12) & 7) != 0;
}

bool mcountinhibit_ir() {
    return (g_proc->get_state()->mcountinhibit->read() >> 2) & 1;
}

bool spike_trapped(reg_t instret_before) {
    state_t* s = g_proc->get_state();
    if (!mcountinhibit_ir()) return s->minstret->read() == instret_before;
    // Fallback while minstret is inhibited: a trap writes m/scause.
    auto& lw = s->log_reg_write;
    return lw.count(((reg_t)CSR_MCAUSE << 4) | 4) || lw.count(((reg_t)CSR_SCAUSE << 4) | 4);
}

int check_trap_state(uint32_t rtl_pc, uint32_t cause, uint32_t tval, uint32_t target) {
    state_t* s = g_proc->get_state();
    char buf[256];
    if ((uint32_t)s->pc != target) {
        snprintf(buf, sizeof buf, "trap target: rtl=%08x spike=%08x (cause %08x)", target, (uint32_t)s->pc, cause);
        return fail(buf, rtl_pc);
    }
    uint32_t sc, se, st;
    if (s->prv == PRV_M) {
        sc = s->mcause->read(); se = s->mepc->read(); st = s->mtval->read();
    } else {
        sc = s->scause->read(); se = s->sepc->read(); st = s->stval->read();
    }
    if (sc != cause || se != rtl_pc || st != tval) {
        snprintf(buf, sizeof buf, "trap regs: rtl cause=%08x epc=%08x tval=%08x / spike cause=%08x epc=%08x tval=%08x (prv %d)",
                 cause, rtl_pc, tval, sc, se, st, (int)s->prv);
        return fail(buf, rtl_pc);
    }
    return 0;
}

} // namespace

extern "C" {

int cosim_init(const char* isa, long long mem_base, long long mem_size, long long start_pc,
               const char* log_path, int verbose) {
    g_verbose = verbose;
    g_sim = new cosim_sim_t((reg_t)mem_base, (reg_t)mem_size);
    g_cfg = new cfg_t();
    g_cfg->isa = strdup(isa);
    g_cfg->priv = "MSU";
    g_cfg->pmpregions = 0;
    g_cfg->mem_layout.clear();
    g_cfg->mem_layout.push_back(mem_cfg_t((reg_t)mem_base, (reg_t)mem_size));
    g_cfg->start_pc.set_global((reg_t)start_pc);
    g_cfg->hartids = {0};
    g_cfg->trigger_count = 0;
    g_sim->set_cfg(g_cfg);

    g_log = fopen((log_path && *log_path) ? log_path : "/dev/null", "w");
    if (!g_log) { perror("[cosim] fopen log"); return 1; }

    g_proc = new processor_t(isa, "MSU", g_cfg, g_sim, 0, false, g_log, std::cerr);
    g_sim->add_hart(g_proc);
    g_proc->enable_log_commits();
    // Sv32: sim_t derives this from the DTB's mmu-type; without it Spike
    // has no MMU (satp writes ignored, page-fault causes not delegable).
    g_proc->set_max_vaddr_bits(32);
    g_proc->reset();
    g_proc->get_state()->pc = (reg_t)start_pc;
    fprintf(stderr, "[cosim] spike lock-step enabled: isa=%s ram=%08llx+%llx start=%08llx log=%s\n",
            isa, mem_base, mem_size, start_pc, (log_path && *log_path) ? log_path : "(none)");
    return 0;
}

// Load the four lane hex files <prefix>_0..3.hex (one byte per line, lane
// k = byte k of each word) at word offset `word_off` of the RAM.
int cosim_load_lanes(const char* prefix, long long word_off) {
    std::vector<uint8_t> lane[4];
    for (int k = 0; k < 4; k++) {
        std::string path = std::string(prefix) + "_" + std::to_string(k) + ".hex";
        FILE* f = fopen(path.c_str(), "r");
        if (!f) { fprintf(stderr, "[cosim] cannot open %s\n", path.c_str()); return 1; }
        char line[64];
        while (fgets(line, sizeof line, f)) {
            if (line[0] == '\n' || line[0] == '/' || line[0] == '@') continue;
            lane[k].push_back((uint8_t)strtoul(line, nullptr, 16));
        }
        fclose(f);
    }
    size_t words = lane[0].size();
    std::vector<uint8_t> buf(words * 4);
    for (size_t i = 0; i < words; i++)
        for (int k = 0; k < 4; k++) buf[i * 4 + k] = (k < 4 && i < lane[k].size()) ? lane[k][i] : 0;
    // Store page-wise through mem_t.
    reg_t off = (reg_t)word_off * 4;
    const size_t chunk = 4096;
    for (size_t i = 0; i < buf.size(); i += chunk) {
        size_t n = std::min(chunk, buf.size() - i);
        if (!g_sim->mem().store(off + i, n, &buf[i])) {
            fprintf(stderr, "[cosim] store outside RAM while loading %s\n", prefix);
            return 1;
        }
    }
    fprintf(stderr, "[cosim] loaded %s: %zu words at %08llx\n", prefix, words,
            (unsigned long long)(g_sim->base() + off));
    return 0;
}

int cosim_retire(int pc_i, int inst_i, int priv, int rd_we, int rd, int rd_val_i,
                 int mem_re, int mem_we, int mem_addr_i, int mem_wdata_i, int mem_wmask,
                 int csr_we, int csr_addr, int csr_wdata_i, long long mtime) {
    uint32_t pc = pc_i, inst = inst_i, rd_val = rd_val_i, mem_addr = mem_addr_i, mem_wdata = mem_wdata_i,
             csr_wdata = csr_wdata_i;
    state_t* s = g_proc->get_state();
    char buf[256];
    push_hist(pc, inst, priv, false, 0);

    if ((uint32_t)s->pc != pc) {
        snprintf(buf, sizeof buf, "pc: rtl=%08x spike=%08x", pc, (uint32_t)s->pc);
        return fail(buf, pc);
    }
    if ((int)s->prv != priv) {
        snprintf(buf, sizeof buf, "priv: rtl=%d spike=%d", priv, (int)s->prv);
        return fail(buf, pc);
    }

    s->time->sync((reg_t)mtime);
    s->mip->backdoor_write_with_mask(~(reg_t)0, 0);   // interrupts are RTL driven
    g_sim->mmio_load_seen = false;
    reg_t instret_before = s->minstret->read();
    g_proc->step(1);
    g_proc->clear_waiting_for_interrupt();
    n_retire++;

    if (spike_trapped(instret_before)) {
        snprintf(buf, sizeof buf, "spike trapped where rtl retired: spike pc=%08x mcause=%08x scause=%08x mtval=%08x stval=%08x",
                 (uint32_t)s->pc, (uint32_t)s->mcause->read(), (uint32_t)s->scause->read(),
                 (uint32_t)s->mtval->read(), (uint32_t)s->stval->read());
        return fail(buf, pc);
    }

    // rd
    bool override = false;
    if (rd_we && rd != 0) {
        if (insn_is_csr(inst) && csr_read_is_impl_defined((inst >> 20) & 0xfff)) override = true;
        if (mem_re && g_sim->mmio_load_seen) { override = true; n_override_mmio++; }
    }
    auto it = s->log_reg_write.find(((reg_t)rd << 4) | 0);
    if (rd_we && rd != 0) {
        if (override) {
            uint32_t sv = it != s->log_reg_write.end() ? (uint32_t)it->second.v[0] : 0;
            if (sv != rd_val) n_override_csr += (mem_re ? 0 : 1);
            s->XPR.write(rd, (reg_t)(int64_t)(int32_t)rd_val);
        } else {
            if (it == s->log_reg_write.end()) {
                snprintf(buf, sizeof buf, "rd: rtl wrote x%d=%08x, spike wrote nothing", rd, rd_val);
                return fail(buf, pc);
            }
            if ((uint32_t)it->second.v[0] != rd_val) {
                snprintf(buf, sizeof buf, "rd: x%d rtl=%08x spike=%08x", rd, rd_val, (uint32_t)it->second.v[0]);
                return fail(buf, pc);
            }
        }
    } else {
        // Spike wrote an XPR the RTL did not (x0 writes are not logged by Spike).
        for (auto& kv : s->log_reg_write) {
            if ((kv.first & 0xf) == 0 && (kv.first >> 4) != 0) {
                snprintf(buf, sizeof buf, "rd: spike wrote x%d=%08x, rtl wrote nothing", (int)(kv.first >> 4),
                         (uint32_t)kv.second.v[0]);
                return fail(buf, pc);
            }
        }
    }

    // memory
    if (mem_re) {
        bool found = false;
        for (auto& t : s->log_mem_read) if ((uint32_t)std::get<0>(t) == mem_addr) found = true;
        if (!found) {
            snprintf(buf, sizeof buf, "load: rtl addr=%08x not in spike log (%zu entries%s)", mem_addr,
                     s->log_mem_read.size(), s->log_mem_read.empty() ? "" : "; first=");
            if (!s->log_mem_read.empty()) {
                char tmp[32];
                snprintf(tmp, sizeof tmp, "%08x", (uint32_t)std::get<0>(s->log_mem_read[0]));
                strncat(buf, tmp, sizeof buf - strlen(buf) - 1);
            }
            return fail(buf, pc);
        }
    }
    if (mem_we) {
        int bytes = __builtin_popcount(mem_wmask & 0xf);
        int shift = 0;
        while (shift < 4 && !((mem_wmask >> shift) & 1)) shift++;
        uint32_t val = mem_wdata >> (8 * shift);
        uint32_t mask = bytes >= 4 ? 0xffffffffu : ((1u << (8 * bytes)) - 1);
        val &= mask;
        bool found = false;
        uint32_t sv = 0, sa = 0; int ss = 0;
        for (auto& t : s->log_mem_write) {
            sa = std::get<0>(t); sv = std::get<1>(t); ss = std::get<2>(t);
            if (sa == mem_addr) { found = true; break; }
        }
        if (!found) {
            snprintf(buf, sizeof buf, "store: rtl addr=%08x val=%08x not in spike log (%zu entries)", mem_addr, val,
                     s->log_mem_write.size());
            return fail(buf, pc);
        }
        uint32_t smask = ss >= 4 ? 0xffffffffu : ((1u << (8 * ss)) - 1);
        if ((sv & smask & mask) != (val & smask)) {
            snprintf(buf, sizeof buf, "store: addr=%08x rtl=%08x(%dB) spike=%08x(%dB)", mem_addr, val, bytes, sv, ss);
            return fail(buf, pc);
        }
    }

    // CSR writes (warn only: WARL masking may legitimately differ)
    if (csr_we && !csr_write_is_lenient(csr_addr)) {
        auto ct = s->log_reg_write.find(((reg_t)csr_addr << 4) | 4);
        uint32_t sv = ct != s->log_reg_write.end() ? (uint32_t)ct->second.v[0] : 0xdeadbeef;
        if (ct == s->log_reg_write.end() || sv != csr_wdata) {
            n_csr_warn++;
            if (n_csr_warn <= 20)
                fprintf(stderr, "[cosim] warn: csr write 0x%03x at pc=%08x rtl=%08x spike=%s%08x\n", csr_addr, pc,
                        csr_wdata, ct == s->log_reg_write.end() ? "(none) " : "", sv);
        }
    }
    return 0;
}

int cosim_trap(int pc_i, int inst_i, int priv, int cause_i, int tval_i, int target_i, long long mtime) {
    uint32_t pc = pc_i, inst = inst_i, cause = cause_i, tval = tval_i, target = target_i;
    state_t* s = g_proc->get_state();
    char buf[256];
    push_hist(pc, inst, priv, true, cause);

    if ((uint32_t)s->pc != pc) {
        snprintf(buf, sizeof buf, "trap pc: rtl=%08x spike=%08x (cause %08x)", pc, (uint32_t)s->pc, cause);
        return fail(buf, pc);
    }
    if ((int)s->prv != priv) {
        snprintf(buf, sizeof buf, "trap priv: rtl=%d spike=%d", priv, (int)s->prv);
        return fail(buf, pc);
    }
    s->time->sync((reg_t)mtime);
    if (cause & 0x80000000u) {
        reg_t bit = (reg_t)1 << (cause & 31);
        s->mip->backdoor_write_with_mask(~(reg_t)0, bit);
    } else {
        s->mip->backdoor_write_with_mask(~(reg_t)0, 0);
    }
    g_sim->mmio_load_seen = false;
    reg_t instret_before = s->minstret->read();
    g_proc->step(1);
    g_proc->clear_waiting_for_interrupt();
    n_trap++;
    // The RTL Core drops any LR/SC reservation whenever it flushes for a
    // trap (mem_flush), which is architecturally permitted. Spike keeps
    // the reservation across a trap, so a later SC.W would diverge (rtl
    // fails, spike succeeds) if an interrupt landed between the LR and the
    // SC. Match the RTL: yield the reservation on every trap.
    g_proc->get_mmu()->yield_load_reservation();
    if (cause & 0x80000000u) s->mip->backdoor_write_with_mask(~(reg_t)0, 0);

    if (!spike_trapped(instret_before)) {
        snprintf(buf, sizeof buf, "rtl trapped (cause %08x tval %08x) but spike retired: spike pc=%08x", cause, tval,
                 (uint32_t)s->pc);
        return fail(buf, pc);
    }
    return check_trap_state(pc, cause, tval, target);
}

void cosim_finish() {
    if (!g_proc) return;
    fprintf(stderr, "[cosim] done: retired=%llu traps=%llu csr_overrides=%llu mmio_overrides=%llu csr_write_warnings=%llu\n",
            (unsigned long long)n_retire, (unsigned long long)n_trap, (unsigned long long)n_override_csr,
            (unsigned long long)n_override_mmio, (unsigned long long)n_csr_warn);
    if (g_log) fclose(g_log);
}

} // extern "C"
