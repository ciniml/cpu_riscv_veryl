// SPDX-License-Identifier: BSL-1.0
// Copyright Kenta Ida 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          https://www.boost.org/LICENSE_1_0.txt)
/**
 * @file usb_phy_rx.veryl
 * @brief USB 2.0 PHY receive path: line sampling, NRZI decode, SYNC
 *        detection, bit un-stuffing and byte assembly (UTMI RX side).
 *
 * Structure mirrors the Gowin USB 2.0 SoftPHY RX pipeline (IPUG781 §3.1:
 * IDES8 -> NRZI decode -> bit unstuff -> data shift -> UTMI):
 *
 *  - The serial front end receives 8 samples per 60 MHz clock of three
 *    receivers (bit 0 = earliest sample, i.e. the IDES8 Q0..Q7 order),
 *    which is one sample per bit at 480 Mbps: the single-ended D+ and
 *    D- comparators (i_dp/i_dn, LVDS input vs. a ~130 mV reference as
 *    in Gowin TN710) and the differential D+/D- receiver (i_dd). In HS
 *    mode all 8 samples are decoded per clock, J/K taken from i_dd and
 *    SE0 (= squelch / HS idle) from i_dp & i_dn both low. In FS/LS mode
 *    only sample 0 of the single-ended comparators
 *    is used (60 MHz = 5x / 40x oversampling) and a simple DPLL that
 *    re-centres on every D+/D- transition picks one sample per bit.
 *  - The decoder is speed-agnostic: it consumes 0..8 line bits per
 *    clock, NRZI-decodes them (bit = no transition), looks for the SYNC
 *    pattern (>= FS_SYNC_ZEROS / HS_SYNC_ZEROS decoded zeros followed by
 *    a one, USB 2.0 §7.1.10: a HS SYNC is 32 bits and hubs may shorten it
 *    to 12, so 6 zeros still accept every legal SYNC while rejecting the
 *    short bursts of line noise a lenient detector would take for a
 *    packet), removes stuffed zeros after six
 *    ones (§7.1.9) and emits one byte per 8 data bits, LSB first.
 *  - End of packet: FS/LS = SE0 (§7.1.13.2); HS = intentional bit-stuff
 *    error 0111111|1 (§7.1.13.2.2). A stuff error that lands exactly on
 *    the 7-bit EOP boundary ends the packet cleanly; any other stuff
 *    error or a non byte-aligned SE0 raises o_rxerror.
 *
 * HS stall: an external CDR/gearbox front end delivers no bits while it
 * is squelched. If a packet (as far as this decoder can tell: a SYNC was
 * seen) delivers no bits for HS_STALL clocks, the packet is abandoned with
 * rxerror; otherwise a noise burst mistaken for a SYNC would keep RxActive
 * asserted until the next real packet, which then would be lost too.
 *
 * HS blanking: after a packet ends (EOP or error) the rest of that word and
 * the next HS_BLANK_WORDS words (16..23 bit times) are ignored, and so are
 * HS_BLANK_WORDS words after our own transmitter releases the bus. A real
 * HS PHY squelches the receiver within a few ns when the differential
 * amplitude collapses; the differential receiver used here keeps toggling
 * for ~10-20 ns while the line rings down to SE0 after the driver turns
 * off, which would otherwise look like a short garbage packet (false SYNC,
 * rxerror) right behind every real one. The inter-packet gap is >= 8 bit
 * times and a SYNC survives losing its first bits, so this cannot hide the
 * next packet. (Per word, not per bit: the per-bit decoder loop is the
 * critical path at 60 MHz.)
 *
 * Bit stuffing accounting starts with the SYNC's final one (ones = 1).
 * o_rxactive rises with the SYNC's final K-K and falls at the first
 * SE0 sample (FS/LS) or the EOP stuff error (HS); the TX side enforces
 * the inter-packet turnaround (§7.1.18) from that point.
 */


module UsbPhyRx
    import usb_pkg::*;
#(
    parameter int unsigned W                 = 8      , // line bits per clock (8 at 60 MHz, 4 at 120 MHz)
    parameter int unsigned FS_CLOCKS_PER_BIT = 5      , // 60 MHz / 12 Mbps
    parameter int unsigned LS_CLOCKS_PER_BIT = 40     , // 60 MHz / 1.5 Mbps
    parameter int unsigned HS_BLANK_WORDS    = 16 / W , // HS: whole words (16 bit times) ignored after a packet end / own transmission
    parameter int unsigned FS_SYNC_ZEROS     = 3      , // decoded zeros required before the SYNC's final one
    parameter int unsigned HS_SYNC_ZEROS     = 6      ,
    parameter int unsigned HS_STALL          = 192 / W, // clocks (400 ns) without line bits inside a HS packet -> abandon
    parameter bit          HS_EN             = 1       // 0: FS / LS only (one line bit per clock at most: the W-wide chain folds away)
) (
    input var logic i_clk,
    input var logic i_rst,

    // W line samples per clock, [0] = earliest.
    input var logic [W-1:0] i_dp      , // single-ended D+ comparator (vs. ~130 mV reference)
    input var logic [W-1:0] i_dn      , // single-ended D- comparator
    input var logic [W-1:0] i_dd      , // differential receiver D+ - D- (HS data; TN710 USB_RX_D+/-)
    input var logic         i_dd_valid, // HS: i_dd carries W new bits this clock (0 = stall, e.g. an external CDR/gearbox had none)

    input var logic [2-1:0] i_xcvr   , // usb_pkg::XCVR_*
    input var logic         i_termsel, // 0: HS termination, 1: FS/LS pull-up
    input var logic         i_tx_oe  , // own transmitter driving: RX squelched

    output var logic [2-1:0] o_linestate, // {D-, D+}
    output var logic         o_rxactive ,
    output var logic         o_rxvalid  ,
    output var logic         o_rxerror  ,
    output var logic [8-1:0] o_data 
);
    // -----------------------------------------------------------------
    // Front end
    // -----------------------------------------------------------------
    logic hs_mode; always_comb hs_mode = HS_EN && (i_xcvr == XCVR_HS) && !i_termsel;
    logic ls_mode; always_comb ls_mode = i_xcvr == XCVR_LS;

    localparam int unsigned                  PHASE_BITS = $clog2(LS_CLOCKS_PER_BIT);
    logic        [PHASE_BITS-1:0] bit_div   ; always_comb bit_div    = ((ls_mode) ? (
        PHASE_BITS'((LS_CLOCKS_PER_BIT - 1))
    ) : (
        PHASE_BITS'((FS_CLOCKS_PER_BIT - 1))
    ));
    logic        [PHASE_BITS-1:0] bit_mid   ; always_comb bit_mid    = ((ls_mode) ? (
        PHASE_BITS'((LS_CLOCKS_PER_BIT / 2))
    ) : (
        PHASE_BITS'((FS_CLOCKS_PER_BIT / 2))
    ));

    logic [2-1:0]          s_prev   ;
    logic [2-1:0]          ls_filt  ;
    logic [PHASE_BITS-1:0] phase    ;
    logic [W-1:0]          fe_j     ; // line level per bit, 1 = J (speed polarity applied)
    logic [W-1:0]          fe_se0   ;
    logic [4-1:0]          fe_n     ; // number of valid entries in fe_j/fe_se0
    logic                  fe_hs    ;
    logic [2-1:0]          linestate;

    logic [2-1:0] s_raw     ; always_comb s_raw      = {i_dn[0], i_dp[0]};
    logic         hs_all_se0; always_comb hs_all_se0 = !(|i_dp) && !(|i_dn);

    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            s_prev    <= LINE_J;
            ls_filt   <= LINE_J;
            phase     <= 0;
            fe_j      <= 0;
            fe_se0    <= 0;
            fe_n      <= 0;
            fe_hs     <= 0;
            linestate <= LINE_J;
        end else begin
            fe_hs <= hs_mode;
            if (i_tx_oe) begin
                fe_n   <= 0;
                phase  <= 0;
                s_prev <= s_raw;
            end else if (hs_mode) begin
                // HS: J/K from the differential receiver, SE0 (squelch
                // substitute) from both single-ended comparators low.
                fe_j      <= i_dd;
                fe_se0    <= ~i_dp & ~i_dn;
                fe_n      <= ((i_dd_valid) ? ( 4'(W) ) : ( 4'd0 ));
                linestate <= ((hs_all_se0) ? ( LINE_SE0 ) : ( {i_dn[W - 1], i_dp[W - 1]} ));
                s_prev    <= s_raw;
                phase     <= 0;
            end else begin
                // 2-sample glitch filter feeds both LineState and the
                // DPLL sample point.
                if (s_raw == s_prev) begin
                    ls_filt <= s_raw;
                end
                linestate <= ls_filt;
                if (s_raw != s_prev) begin
                    phase <= 0;
                end else if (phase == bit_div) begin
                    phase <= 0;
                end else begin
                    phase <= phase + 1;
                end
                s_prev <= s_raw;
                if (phase == bit_mid) begin
                    fe_n      <= 4'd1;
                    fe_j[0]   <= ((ls_mode) ? ( ls_filt[1] ) : ( ls_filt[0] ));
                    fe_se0[0] <= ls_filt == LINE_SE0;
                end else begin
                    fe_n <= 0;
                end
            end
        end
    end

    always_comb o_linestate = linestate;

    // -----------------------------------------------------------------
    // NRZI decode / SYNC / unstuff / byte assembly
    // -----------------------------------------------------------------
    logic         active  ;
    logic         prev_j  ;
    logic [3-1:0] ones    ;
    logic [3-1:0] zero_run;
    logic [3-1:0] bitcnt  ;
    logic [8-1:0] sh      ;
    logic         err_wait; // FS: ignore line until next SE0 after an error
    logic [3-1:0] blank   ; // HS: remaining blanked words
    logic [6-1:0] stall   ; // HS: clocks without bits inside a packet
    logic         rxvalid ;
    logic         rxerror ;
    logic [8-1:0] rxdata  ;

    logic         n_active  ;
    logic         n_prev_j  ;
    logic [3-1:0] n_ones    ;
    logic [3-1:0] n_zero_run;
    logic [3-1:0] n_bitcnt  ;
    logic [8-1:0] n_sh      ;
    logic         n_err_wait;
    logic [3-1:0] n_blank   ;
    logic         n_done    ; // packet ended in this word: ignore its remaining bits
    logic         n_valid   ;
    logic         n_error   ;
    logic [8-1:0] n_data    ;
    logic         b         ;

    always_comb begin
        n_active   = active;
        n_prev_j   = prev_j;
        n_ones     = ones;
        n_zero_run = zero_run;
        n_bitcnt   = bitcnt;
        n_sh       = sh;
        n_err_wait = err_wait;
        n_blank    = blank;
        n_done     = 0;
        n_valid    = 0;
        n_error    = 0;
        n_data     = rxdata;
        b          = 0;
        if (fe_n != 0 && blank != 0) begin
            // HS post-packet blanking: whole word dropped, keep the NRZI reference
            n_blank    = blank - 1;
            n_prev_j   = fe_j[W - 1];
            n_zero_run = 0;
            n_done     = 1;
        end
        for (int i = 0; i < W; i++) begin
            if ((4'(i)) < fe_n) begin
                if (n_done) begin
                    // (blanked word, or the packet ended earlier in this word)
                end else if (fe_se0[i]) begin
                    if (n_active) begin
                        // FS/LS EOP, or an unexpected SE0 inside an HS
                        // packet (HS packets end with the EOP stuff
                        // error before the line returns to SE0).
                        n_error  = (n_bitcnt != 0) || fe_hs;
                        n_active = 0;
                        if (fe_hs) begin
                            n_blank = 3'(HS_BLANK_WORDS);
                            n_done  = 1;
                        end
                    end
                    n_err_wait = 0;
                    n_zero_run = 0;
                    n_prev_j   = 1;
                    n_ones     = 0;
                end else begin
                    b        = fe_j[i] == n_prev_j;
                    n_prev_j = fe_j[i];
                    if (n_active) begin
                        if (n_ones == 3'd6) begin
                            // Expect a stuffed zero.
                            n_ones = 0;
                            if (b) begin
                                n_active = 0;
                                if (fe_hs) begin
                                    // HS EOP = 0 + 7 ones with no stuffing:
                                    // the error fires after 7 data bits.
                                    n_error = n_bitcnt != 3'd7;
                                    n_blank = 3'(HS_BLANK_WORDS);
                                    n_done  = 1;
                                end else begin
                                    n_error    = 1;
                                    n_err_wait = 1;
                                end
                            end
                        end else begin
                            n_sh = {b, n_sh[7:1]};
                            if (b) begin
                                n_ones = n_ones + 1;
                            end else begin
                                n_ones = 0;
                            end
                            if (n_bitcnt == 3'd7) begin
                                n_valid  = 1;
                                n_data   = n_sh;
                                n_bitcnt = 0;
                            end else begin
                                n_bitcnt = n_bitcnt + 1;
                            end
                        end
                    end else if (!n_err_wait) begin
                        // SYNC search: zeros (KJ alternation) then a one.
                        if (b) begin
                            if (n_zero_run >= (((fe_hs) ? ( 3'(HS_SYNC_ZEROS) ) : ( 3'(FS_SYNC_ZEROS) )))) begin
                                n_active = 1;
                                n_ones   = 1; // SYNC's final one counts
                                n_bitcnt = 0;
                                n_sh     = 0;
                            end
                            n_zero_run = 0;
                        end else if (n_zero_run != 3'd7) begin
                            n_zero_run = n_zero_run + 1;
                        end
                    end
                end
            end
        end
    end

    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            active   <= 0;
            prev_j   <= 1;
            ones     <= 0;
            zero_run <= 0;
            bitcnt   <= 0;
            sh       <= 0;
            err_wait <= 0;
            blank    <= 0;
            stall    <= 0;
            rxvalid  <= 0;
            rxerror  <= 0;
            rxdata   <= 0;
        end else if (i_tx_oe) begin
            active   <= 0;
            prev_j   <= 1;
            ones     <= 0;
            zero_run <= 0;
            bitcnt   <= 0;
            err_wait <= 0;
            blank    <= ((hs_mode) ? ( 3'(HS_BLANK_WORDS) ) : ( 0 ));
            stall    <= 0;
            rxvalid  <= 0;
            rxerror  <= 0;
        end else begin
            active   <= n_active;
            prev_j   <= n_prev_j;
            ones     <= n_ones;
            zero_run <= n_zero_run;
            bitcnt   <= n_bitcnt;
            sh       <= n_sh;
            err_wait <= n_err_wait;
            blank    <= n_blank;
            rxvalid  <= n_valid;
            rxerror  <= n_error;
            rxdata   <= n_data;
            if (fe_hs && n_active && fe_n == 0) begin
                if (stall == 6'((HS_STALL - 1))) begin
                    active  <= 0;
                    rxerror <= 1;
                    blank   <= 3'(HS_BLANK_WORDS);
                    stall   <= 0;
                end else begin
                    stall <= stall + 1;
                end
            end else begin
                stall <= 0;
            end
        end
    end

    always_comb o_rxactive = active;
    always_comb o_rxvalid  = rxvalid;
    always_comb o_rxerror  = rxerror;
    always_comb o_data     = rxdata;
endmodule
//# sourceMappingURL=usb_phy_rx.sv.map
