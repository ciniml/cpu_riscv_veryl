// SPDX-License-Identifier: BSL-1.0
// Copyright Kenta Ida 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          https://www.boost.org/LICENSE_1_0.txt)
/**
 * @file os_cdr.veryl
 * @brief Blind-oversampling clock/data recovery on a parallel sample word
 *        (EasyCDR-compatible datapath for the Gowin OSIDES32 primitive).
 *
 * Input: SAMPLES samples per clock, uniformly spaced, OSR samples per unit
 * interval, i_samples[0] = earliest. With OSIDES32 at 1 Gbps this is
 * 32 samples / 125 MHz clock, 4 per UI (4-phase 500 MHz x 2 IODELAY taps).
 *
 * Algorithm (per clock word):
 *  1. transitions t[i] = s[i] ^ s[i-1] (s[-1] = last sample of the
 *     previous word); count them per phase class i mod OSR
 *  2. accumulate over 2^WINDOW_LOG2 words; the class with most transitions
 *     is the eclass phase e, the data phase is e + OSR/2
 *  3. track: when the best class moves by +/-1 (and beats the current one
 *     by MARGIN) the sample pointer moves by one sample. A pointer pstep
 *     across the word boundary yields 7 or 9 bits in that word instead
 *     of 8 - that is the bit slip a plesiochronous link needs
 *     (+/-5000 ppm = one slip every ~200 UI).
 *  4. extract: bits at pointer, pointer+OSR, ... within the word.
 *     o_bits[0] is the earliest; o_nbits = 7, 8 or 9 (for OSR=4).
 *
 * i_freeze holds the phase (for eye scans: with the phase frozen, sweeping
 * the IODELAY taps moves the sample point across the eye while the BERT
 * counts errors). While i_reacq is high the phase is re-acquired on every
 * word that carries enough transitions (jump to the best class) instead of
 * tracked (burst links: hold it while the line is idle, and for as long as
 * the idle detector lags the line; the phase drifts arbitrarily between
 * packets and the smoothed histogram would otherwise keep the old phase).
 * DLY delays the extraction data path by DLY words behind the histogram, so
 * the acquisition made from the first active words is applied to those same
 * words: with DLY = 9 (the acquisition latency) the first word of a burst is
 * already extracted at the right phase and no bit is duplicated or lost
 * inside a preamble/SYNC. o_lock: the eclass histogram is concentrated
 * (>= half the transitions in one class) and the line is toggling.
 */
module OsCdr #(
    parameter int unsigned SAMPLES = 32,
    parameter int unsigned OSR     = 4 ,
    parameter int unsigned IIR     = 1 , // smoothing: time constant 2^IIR words
    parameter int unsigned HYST    = 2 , // step when the neighbour cost is lower by more than this
    parameter int unsigned ACT_MIN = 2 , // minimum transitions per word (smoothed) for lock
    parameter int unsigned DLY     = 0 , // extraction delay in words (9 = acquisition latency, burst links)
    parameter int unsigned FRAC    = 0  // fractional histogram bits: with ~1 transition per word or less
    // (one symbol per word) the integer IIR decay acc >> IIR rounds to 0
    // and every class saturates; HYST is in the scaled (x 2^FRAC) units
) (
    input var logic i_clk,
    input var logic i_rst,

    input var logic [SAMPLES-1:0]     i_samples    ,
    input var logic                   i_freeze     ,
    input var logic                   i_reacq      , // level: re-acquire the phase on every active word
    input var logic                   i_phase_force, // with i_freeze: hold the data sample class at i_phase_val (eye scans)
    input var logic [$clog2(OSR)-1:0] i_phase_val  ,
    input var logic                   i_phase_ofs  , // acquire at best + i_phase_val (mod OSR) and do not track: eye scan relative to the preamble

    output var logic [(SAMPLES / OSR + 1)-1:0]                          o_bits     ,
    output var logic [4-1:0]                                            o_nbits    ,
    output var logic [$clog2(OSR)-1:0]                                  o_phase    , // current data sample class
    output var logic                                                    o_lock     ,
    output var logic                                                    o_slip     , // pulse: pointer moved
    output var logic [OSR-1:0][$clog2(SAMPLES / OSR + 1)-1:0]           o_cnt      , // transitions per class in the last word (histograms)
    output var logic                                                    o_acq      , // phase acquired and tracking (outside a re-acquisition window)
    output var logic [($clog2(SAMPLES / OSR + 1) + IIR + 1 + FRAC)-1:0] o_acc_first, // smoothed transition count, class 0 (external phase loops)
    output var logic [($clog2(SAMPLES / OSR + 1) + IIR + 1 + FRAC)-1:0] o_acc_last  // class OSR-1
);
    localparam int unsigned BPW = SAMPLES / OSR; // bits per word, nominal (8)
    localparam int unsigned CW  = $clog2(BPW + 1); // per-word class count (0..8)
    localparam int unsigned AW  = CW + IIR + 1 + FRAC; // smoothed count (max BPW * 2^(IIR+FRAC))
    localparam int unsigned CSW = AW + 1; // cost width
    localparam int unsigned TW  = AW + 2; // total width
    localparam int unsigned ACT = ACT_MIN << (IIR + FRAC);
    localparam int unsigned DW  = $clog2(OSR); // class index width

    // ---- transitions and per-class counts ----
    logic                   prev_last; // s[-1]
    logic [SAMPLES-1:0]     trans    ;
    logic [OSR-1:0][CW-1:0] cnt      ;
    always_comb begin
        trans[0] = i_samples[0] ^ prev_last;
        for (int i = 1; i < SAMPLES; i++) begin
            trans[i] = i_samples[i] ^ i_samples[i - 1];
        end
        for (int c = 0; c < OSR; c++) begin
            cnt[c] = 0;
        end
        for (int i = 0; i < SAMPLES; i++) begin
            cnt[i % OSR] = cnt[i % OSR] + trans[i];
        end
    end

    // stage 1: registered per-class counts (keeps the 32-sample XOR +
    // popcount tree out of the accumulator's cycle)
    logic [OSR-1:0][CW-1:0] cnt_r;
    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            cnt_r <= 0;
        end else begin
            cnt_r <= cnt;
        end
    end

    // ---- smoothed histogram and cost of the data-sample classes ----
    logic [OSR-1:0][AW-1:0] acc  ;
    logic [OSR-1:0][AW-1:0] acc_c; // IIR histogram update (whole-vector register below)
    logic [DW-1:0]          dsel ; // data sample class (pointer mod OSR)
    logic                   have ; // acquired once
    logic [TW-1:0]          tot_a; // total delayed to line up with the registered argmin (best, 4 stages)
    logic [TW-1:0]          tot_b;
    logic [TW-1:0]          tot_c;
    logic [TW-1:0]          tot_d;
    logic                   lock ;
    logic [2-1:0]           pstep; // 0 none, 1 +1, 2 -1, 3 jump
    logic [DW-1:0]          jump ;
    logic [2-1:0]           ldir ; // last step direction (1 = +1, 2 = -1): a
    // step in the same direction needs no
    // hysteresis (frequency offset tracking),
    // a reversal needs the full HYST (no dither)
    logic [4-1:0] badc; // consecutive words with a bad eye

    always_comb begin
        for (int c = 0; c < OSR; c++) begin
            acc_c[c] = acc[c] - (acc[c] >> IIR) + ((AW'(cnt_r[c])) << FRAC);
        end
    end

    // cost/total: the combinational values feed the (registered) decision
    // flags directly; the registered copies feed the acquisition argmin and
    // the activity check (latency-insensitive users)
    logic [OSR-1:0][CSW-1:0] cost_c ;
    logic [TW-1:0]           total_c;
    logic [OSR-1:0][CSW-1:0] cost   ;
    logic [TW-1:0]           total  ;
    // acquisition cost: the adjacent classes weighted 3, the next ring 2, the
    // next 1 (OSR >= 8), so that with all transitions in one class (a
    // preamble / USB SYNC) the argmin lands in the middle of the eye instead
    // of on the first zero-cost class next to the edge. Two register stages:
    // the three ring pair-sums, then the weighted sum.
    localparam int unsigned           CCW   = CSW + 3;
    logic        [DW-1:0]  best ;
    logic        [CCW-1:0] bestc;
    // (packed: the Gowin synthesizer maps unpacked arrays of this shape to register "RAM")
    logic [OSR-1:0][CSW-1:0] ring1_c; // acc[d-1] + acc[d+2]
    logic [OSR-1:0][CSW-1:0] ring2_c; // acc[d-2] + acc[d+3]
    logic [OSR-1:0][CSW-1:0] ring1  ;
    logic [OSR-1:0][CSW-1:0] ring2  ;
    logic [OSR-1:0][CCW-1:0] ccost_c;
    logic [OSR-1:0][CCW-1:0] ccost  ;
    always_comb begin
        total_c = 0;
        for (int d = 0; d < OSR; d++) begin
            cost_c[d]  = acc[d] + acc[(d + 1) % OSR];
            total_c    = total_c + acc[d];
            ring1_c[d] = acc[(d + OSR - 1) % OSR] + acc[(d + 2) % OSR];
            ring2_c[d] = acc[(d + OSR - 2) % OSR] + acc[(d + 3) % OSR];
            ccost_c[d] = CCW'(cost[d]);
            if (OSR >= 8) begin
                ccost_c[d] = (CCW'(cost[d])) * 3 + (CCW'(ring1[d])) * 2 + (CCW'(ring2[d]));
            end else if (OSR >= 4) begin
                ccost_c[d] = (CCW'(cost[d])) * 2 + (CCW'(ring1[d]));
            end
        end
    end
    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            cost  <= 0;
            ring1 <= 0;
            ring2 <= 0;
            ccost <= 0;
            total <= 0;
        end else begin
            cost  <= cost_c;
            ring1 <= ring1_c;
            ring2 <= ring2_c;
            ccost <= ccost_c;
            total <= total_c;
        end
    end
    // best (argmin ccost) is only used for acquisition: three-stage minimum
    // (pairs, pairs of winners, final), all registered, any OSR;
    // best lags total by four clocks (ccost, mp, mq, best)
    localparam int unsigned                   NP     = (OSR + 1) / 2;
    logic        [NP-1:0][DW-1:0]  mp_i  ;
    logic        [NP-1:0][CCW-1:0] mp_v  ;
    logic        [NP-1:0][DW-1:0]  mp_i_c;
    logic        [NP-1:0][CCW-1:0] mp_v_c;
    // second stage: pairs of pair winners (registered), third: final (registered)
    localparam int unsigned                   NQ      = (NP + 1) / 2;
    logic        [NQ-1:0][DW-1:0]  mq_i   ;
    logic        [NQ-1:0][CCW-1:0] mq_v   ;
    logic        [NQ-1:0][DW-1:0]  mq_i_c ;
    logic        [NQ-1:0][CCW-1:0] mq_v_c ;
    logic        [DW-1:0]          best_c ;
    logic        [CCW-1:0]         bestc_c;
    always_comb begin
        for (int p = 0; p < NP; p++) begin
            if ((2 * p + 1 < OSR) && (ccost[(2 * p + 1) % OSR] < ccost[2 * p])) begin
                mp_i_c[p] = DW'((2 * p + 1));
                mp_v_c[p] = ccost[(2 * p + 1) % OSR];
            end else begin
                mp_i_c[p] = DW'((2 * p));
                mp_v_c[p] = ccost[2 * p];
            end
        end
        for (int q = 0; q < NQ; q++) begin
            if ((2 * q + 1 < NP) && (mp_v[(2 * q + 1) % NP] < mp_v[2 * q])) begin
                mq_i_c[q] = mp_i[(2 * q + 1) % NP];
                mq_v_c[q] = mp_v[(2 * q + 1) % NP];
            end else begin
                mq_i_c[q] = mp_i[2 * q];
                mq_v_c[q] = mp_v[2 * q];
            end
        end
        best_c  = mq_i[0];
        bestc_c = mq_v[0];
        for (int q = 1; q < NQ; q++) begin
            if (mq_v[q] < bestc_c) begin
                best_c  = mq_i[q];
                bestc_c = mq_v[q];
            end
        end
    end
    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            mp_i  <= 0;
            mp_v  <= 0;
            mq_i  <= 0;
            mq_v  <= 0;
            best  <= 0;
            bestc <= 0;
        end else begin
            mp_i  <= mp_i_c;
            mp_v  <= mp_v_c;
            mq_i  <= mq_i_c;
            mq_v  <= mq_v_c;
            best  <= best_c;
            bestc <= bestc_c;
        end
    end
    // Decision flags computed for every candidate class in parallel (constant
    // indices), then selected by dsel: keeps the dsel -> mux -> compare ->
    // dsel loop to a single 1-bit mux.
    logic [OSR-1:0] up_h  ; // cost[d+1] + HYST < cost[d]
    logic [OSR-1:0] up_0  ; // cost[d+1]        < cost[d]
    logic [OSR-1:0] dn_h  ;
    logic [OSR-1:0] dn_0  ;
    logic [OSR-1:0] bad   ; // cost[d]*2 > total
    logic [OSR-1:0] good  ; // cost[d]*4 <= total
    logic [OSR-1:0] up_h_c;
    logic [OSR-1:0] up_0_c;
    logic [OSR-1:0] dn_h_c;
    logic [OSR-1:0] dn_0_c;
    logic [OSR-1:0] bad_c ;
    logic [OSR-1:0] good_c;
    always_comb begin
        for (int d = 0; d < OSR; d++) begin
            // cost[d+1] + H < cost[d]  <=>  acc[d+2] + H < acc[d]   (acc[d+1] cancels)
            // cost[d-1] + H < cost[d]  <=>  acc[d-1] + H < acc[d+1] (acc[d] cancels)
            up_h_c[d] = acc[(d + 2) % OSR] + AW'(HYST) < acc[d];
            up_0_c[d] = acc[(d + 2) % OSR] < acc[d];
            dn_h_c[d] = acc[(d + OSR - 1) % OSR] + AW'(HYST) < acc[(d + 1) % OSR];
            dn_0_c[d] = acc[(d + OSR - 1) % OSR] < acc[(d + 1) % OSR];
            // lock quality from the registered cost/total (latency-insensitive)
            bad_c[d]  = (TW'(cost[d])) * 2 > total;
            good_c[d] = (TW'(cost[d])) * 4 <= total;
        end
    end
    // registered: the comparators (adder + compare) get their own cycle
    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            up_h <= 0;
            up_0 <= 0;
            dn_h <= 0;
            dn_0 <= 0;
            bad  <= 0;
            good <= 0;
        end else begin
            up_h <= up_h_c;
            up_0 <= up_0_c;
            dn_h <= dn_h_c;
            dn_0 <= dn_0_c;
            bad  <= bad_c;
            good <= good_c;
        end
    end
    logic go_up  ; always_comb go_up   = ((ldir == 2'd1) ? ( up_0[dsel] ) : ( up_h[dsel] ));
    logic go_dn  ; always_comb go_dn   = ((ldir == 2'd2) ? ( dn_0[dsel] ) : ( dn_h[dsel] ));
    logic eye_bad; always_comb eye_bad = bad[dsel];
    logic eye_ok ; always_comb eye_ok  = good[dsel];

    // ---- delayed data path (see DLY) ----
    logic [SAMPLES-1:0] s_x;
    if (DLY == 0) begin :g_nodly
        always_comb s_x = i_samples;
    end else begin :g_dly
        logic [SAMPLES-1:0] s_d [DLY];
        always_ff @ (posedge i_clk) begin
            if (i_rst) begin
                for (int k = 0; k < DLY; k++) begin
                    s_d[k] <= 0;
                end
            end else begin
                s_d[0] <= i_samples;
                for (int k = 1; k < DLY; k++) begin
                    s_d[k] <= s_d[k - 1];
                end
            end
        end
        always_comb s_x = s_d[DLY - 1];
    end

    // ---- sample pointer and extraction ----
    // posu = (index of the first data sample of this word) + 1, range 0..OSR+1
    // (0 means sample -1 = the previous word's last sample).
    logic [4-1:0]         posu     ;
    logic                 prev_tail; // sample [-1]
    logic [(BPW + 1)-1:0] bits     ;
    logic [4-1:0]         nbits    ;
    logic [4-1:0]         posu_next;
    // Extraction: posu takes only OSR+2 values, so select with a case of
    // constant slices instead of a dynamic index (much shallower logic).
    function automatic logic [(BPW + 1)-1:0] extract(
        input var int unsigned               p   ,
        input var logic        [SAMPLES-1:0] s   ,
        input var logic                      tail
    ) ;
        logic [(BPW + 1)-1:0] o;
        o = 0;
        for (int j = 0; j < (BPW + 1); j++) begin
            if (p + OSR * j < SAMPLES + 1) begin
                // index 0 = the tail sample; the select below is kept
                // non-negative so elaboration never sees s[-1]
                o[j] = ((p + OSR * j == 0) ? ( tail ) : ( s[(((p + OSR * j == 0) ? ( 1 ) : ( p + OSR * j ))) - 1] ));
            end
        end
        return o;
    endfunction
    function automatic logic [4-1:0] nbits_of(
        input var int unsigned p
    ) ;
        logic [4-1:0] n;
        n = 0;
        for (int j = 0; j < (BPW + 1); j++) begin
            if (p + OSR * j < SAMPLES + 1) begin
                n = n + 1;
            end
        end
        return n;
    endfunction
    always_comb begin
        bits  = 0;
        nbits = 0;
        for (int p = 0; p < (OSR + 2); p++) begin
            if (posu == 4'(p)) begin
                bits  = extract(p, s_x, prev_tail);
                nbits = nbits_of(p);
            end
        end
        // (posu-1) + OSR*nbits - SAMPLES + 1
        posu_next = posu + (4'(OSR) * nbits) - 4'(SAMPLES);
    end

    always_comb o_phase     = dsel;
    always_comb o_cnt       = cnt_r;
    always_comb o_acq       = have && !i_reacq;
    always_comb o_lock      = lock;
    always_comb o_acc_first = acc[0];
    always_comb o_acc_last  = acc[OSR - 1];

    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            prev_last <= 1'b0;
            prev_tail <= 1'b0;
            acc       <= 0;
            dsel      <= 0;
            have      <= 1'b0;
            tot_a     <= 0;
            tot_b     <= 0;
            tot_c     <= 0;
            tot_d     <= 0;
            lock      <= 1'b0;
            pstep     <= 0;
            jump      <= 0;
            ldir      <= 0;
            badc      <= 0;
            posu      <= 1;
            o_bits    <= 0;
            o_nbits   <= 0;
            o_slip    <= 1'b0;
        end else begin
            prev_last <= i_samples[SAMPLES - 1];
            prev_tail <= s_x[SAMPLES - 1];

            // output this word's bits
            o_bits  <= bits;
            o_nbits <= nbits;
            o_slip  <= 1'b0;

            // pointer for the next word (+ pending phase step decided last word)
            case (pstep)
                2'd1: begin
                    posu   <= posu_next + 1;
                    o_slip <= 1'b1;
                end
                2'd2: begin
                    posu   <= posu_next - 1;
                    o_slip <= 1'b1;
                end
                2'd3: begin
                    // classes 0 and OSR-1 have two pointer representations
                    // (OSR+1 / 0 = the tail sample): take the one nearest the
                    // natural continuation, so a jump by one class is a one
                    // sample step and does not duplicate or drop a bit
                    if (jump == DW'((OSR - 1)) && posu_next <= 4'((OSR / 2))) begin
                        posu <= 0;
                    end else if (jump == 0 && posu_next >= 4'((OSR / 2 + 1))) begin
                        posu <= 4'((OSR + 1));
                    end else begin
                        posu <= (4'(jump)) + 1;
                    end
                    o_slip <= 1'b1;
                end
                default: posu <= posu_next;
            endcase
            pstep <= 0;

            // IIR histogram
            acc <= acc_c;
            // lock (Schmitt): set when transitions are present and few of
            // them sit next to the chosen data sample (<= 1/4 in the two
            // adjacent classes); clear when more than half do (random
            // data / no eye) or the line is idle
            // adjacent classes); clear when more than half do (random data /
            // no eye) for 8 consecutive words, or immediately when idle.
            // The persistence rides through the brief imbalance right
            // before a tracking step at large frequency offsets.
            if (!have || total < TW'(ACT)) begin
                lock <= 1'b0;
                badc <= 0;
            end else if (eye_bad) begin
                if (badc == 4'd8) begin
                    lock <= 1'b0;
                end else begin
                    badc <= badc + 1;
                end
            end else begin
                badc <= 0;
                if (eye_ok) begin
                    lock <= 1'b1;
                end
            end

            // best lags total by four clocks: qualify the acquisition with
            // the delayed total so the jump uses a histogram that already
            // contains the transitions it was triggered by
            tot_a <= total;
            tot_b <= tot_a;
            tot_c <= tot_b;
            tot_d <= tot_c;
            if (i_reacq) begin
                have <= 1'b0;
            end
            if (i_freeze && i_phase_force) begin
                if (dsel != i_phase_val) begin
                    dsel  <= i_phase_val;
                    jump  <= i_phase_val;
                    pstep <= 2'd3;
                end
            end else if (!i_freeze) begin
                if (!have || i_reacq) begin
                    // acquisition (a jump to the current class leaves the pointer alone)
                    if (tot_d >= TW'(ACT)) begin
                        have  <= !i_reacq;
                        dsel  <= ((i_phase_ofs) ? ( best + i_phase_val ) : ( best )); // (wraps mod OSR)
                        jump  <= ((i_phase_ofs) ? ( best + i_phase_val ) : ( best ));
                        pstep <= 2'd3;
                    end
                end else if (i_phase_ofs) begin
                    // eye scan: hold the offset class, no tracking
                end else if (go_up) begin
                    pstep <= 2'd1;
                    ldir  <= 2'd1;
                    dsel  <= ((dsel == DW'((OSR - 1))) ? ( 0 ) : ( dsel + 1 )); // mod OSR
                end else if (go_dn) begin
                    pstep <= 2'd2;
                    ldir  <= 2'd2;
                    dsel  <= ((dsel == 0) ? ( DW'((OSR - 1)) ) : ( dsel - 1 ));
                end
            end
        end
    end
endmodule
//# sourceMappingURL=os_cdr.sv.map
