// SPDX-License-Identifier: BSL-1.0
// Copyright Kenta Ida 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          https://www.boost.org/LICENSE_1_0.txt)
/**
 * @file usb_phy_tx.veryl
 * @brief USB 2.0 PHY transmit path: SYNC/EOP generation, bit stuffing,
 *        NRZI encoding and serialisation (UTMI TX side).
 *
 * Mirrors the Gowin SoftPHY TX pipeline (IPUG781 §3.1: UTMI -> data
 * shift -> bit stuff -> NRZI -> OSER8). Encoded line bits are queued in
 * a small elastic buffer (up to 10 bits enter per accepted byte: 8 data
 * bits plus at most two stuffed zeros) and drained at the line rate:
 * 8 bits per clock in HS (one OSER8 word), one bit every 5 / 40 clocks
 * in FS / LS.
 *
 * UTMI behaviour (UTMI 1.05 §5.3):
 *  - TxValid rising while idle starts a packet: SYNC (8 bits FS/LS,
 *    32 bits HS, §7.1.10) is queued, then bytes are accepted whenever
 *    TxReady is high (buffer has room for 10 bits).
 *  - TxValid low while in the data phase queues the EOP: FS/LS = SE0 x2
 *    + J x1 then release (§7.1.13.2); HS = 0 + 7 ones without stuffing
 *    (§7.1.13.2.2) then release. In HS the release happens on an 8-bit
 *    boundary, so the last level may be held for up to 7 extra bit
 *    times (~15 ns); harmless, the hub sees a slightly longer EOP.
 *  - OpMode RAW (2'b10): no SYNC/EOP/stuffing/NRZI, data bits map
 *    directly to line levels (1 = J, 0 = K), used for Chirp K.
 *  - OpMode NON_DRIVING: the transmitter never drives.
 *
 * i_tx_allowed is the bus turnaround guard from the PHY top (receiver
 * idle and the minimum inter-packet gap of §7.1.18 elapsed).
 */


module UsbPhyTx
    import usb_pkg::*;
#(
    parameter int unsigned SW                = 8 , // line samples per clock (8 at 60 MHz, 4 at 120 MHz)
    parameter int unsigned FS_CLOCKS_PER_BIT = 5 ,
    parameter int unsigned LS_CLOCKS_PER_BIT = 40,
    parameter bit          HS_EN             = 1  // 0: FS / LS only
) (
    input var logic i_clk,
    input var logic i_rst,

    input  var logic         i_txvalid,
    input  var logic [8-1:0] i_data   ,
    output var logic         o_txready,

    input var logic [2-1:0] i_xcvr      ,
    input var logic [2-1:0] i_opmode    ,
    input var logic         i_tx_allowed,

    // SW line samples per clock, [0] = earliest.
    output var logic [SW-1:0] o_dp,
    output var logic [SW-1:0] o_dn,
    output var logic          o_oe,

    output var logic o_tx_active
);
    typedef enum logic [3-1:0] {
        State_Idle,
        State_Sync,
        State_Data,
        State_Raw,
        State_Drain
    } State;

    localparam int unsigned BUF_BITS   = 32;
    localparam int unsigned PHASE_BITS = $clog2(LS_CLOCKS_PER_BIT);

    logic                  hs_mode; always_comb hs_mode = HS_EN && i_xcvr == XCVR_HS;
    logic                  ls_mode; always_comb ls_mode = i_xcvr == XCVR_LS;
    logic [PHASE_BITS-1:0] bit_div; always_comb bit_div = ((ls_mode) ? (
        PHASE_BITS'((LS_CLOCKS_PER_BIT - 1))
    ) : (
        PHASE_BITS'((FS_CLOCKS_PER_BIT - 1))
    ));

    State                  state   ;
    logic [BUF_BITS-1:0]   bl      ; // queued line levels, 1 = J, [0] = next out
    logic [BUF_BITS-1:0]   bs      ; // queued SE0 flags
    logic [6-1:0]          cnt     ;
    logic [PHASE_BITS-1:0] phase   ;
    logic                  last    ; // level of the most recently queued bit
    logic [3-1:0]          ones    ;
    logic [2-1:0]          sync_idx;
    logic                  eop_done;
    logic [SW-1:0]         cur_lv  ;
    logic [SW-1:0]         cur_se  ;
    logic                  oe      ;
    logic                  half    ; // SW == 4: which nibble of the held byte goes next

    State                  n_state   ;
    logic [BUF_BITS-1:0]   n_bl      ;
    logic [BUF_BITS-1:0]   n_bs      ;
    logic [6-1:0]          n_cnt     ;
    logic [PHASE_BITS-1:0] n_phase   ;
    logic                  n_last    ;
    logic [3-1:0]          n_ones    ;
    logic [2-1:0]          n_sync_idx;
    logic                  n_eop_done;
    logic [SW-1:0]         n_cur_lv  ;
    logic [SW-1:0]         n_cur_se  ;
    logic                  n_oe      ;
    logic                  n_half    ;
    logic                  db        ;
    logic [3-1:0]          bi        ; // bit index within the held byte

    // SYNC chunk (State::Sync). Declared here, not as block-local lets inside the always_comb branch:
    // GowinSynthesis infers a latch for a block-local variable assigned on only some paths
    // (EX2420), and in HS (sync_idx-dependent) that latch broke the SYNC on some placements.
    logic         last_chunk; always_comb last_chunk = ((hs_mode) ? ( (sync_idx == 2'd3) ) : ( 1'b1 ));
    logic [8-1:0] chunk     ; always_comb chunk      = ((last_chunk) ? ( 8'b00101010 ) : ( 8'b10101010 ));

    logic txready; always_comb txready = ((state == State_Data) || (state == State_Raw)) && (cnt <= 6'd22);

    // Input register stage: the byte source (descriptor ROM / bulk FIFO mux
    // in the SIE) and the bit stuffer's variable-index insert are each deep
    // enough that back to back they miss 60 MHz on the GW5A. The register
    // is refilled whenever it is empty or the stuffer takes its byte, so the
    // UTMI handshake keeps its one-byte-per-clock throughput.
    // At SW == 4 (120 MHz) a byte is stuffed in two nibble steps, which halves the
    // per-clock chain; the byte is taken from the link when its second nibble goes.
    logic         v_r ;
    logic [8-1:0] d_r ;
    logic         take; always_comb take = !v_r || (txready && ((SW != 4) || half));
    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            v_r <= 0;
            d_r <= 0;
        end else if (take) begin
            v_r <= i_txvalid;
            d_r <= i_data;
        end
    end

    always_comb begin
        n_state    = state;
        n_bl       = bl;
        n_bs       = bs;
        n_cnt      = cnt;
        n_phase    = phase;
        n_last     = last;
        n_ones     = ones;
        n_sync_idx = sync_idx;
        n_eop_done = eop_done;
        n_cur_lv   = cur_lv;
        n_cur_se   = cur_se;
        n_oe       = oe;
        n_half     = half;
        db         = 0;
        bi         = 0;

        // ---------------- pop / serialise ----------------
        if (state != State_Idle) begin
            if (hs_mode) begin
                if (n_cnt >= 6'(SW)) begin
                    n_cur_lv = n_bl[SW - 1:0];
                    n_cur_se = n_bs[SW - 1:0];
                    n_bl     = n_bl >> SW;
                    n_bs     = n_bs >> SW;
                    n_cnt    = n_cnt - 6'(SW);
                    n_oe     = 1;
                end else if (n_cnt != 0) begin
                    // Partial final word: pad with the last level.
                    for (int i = 0; i < SW; i++) begin
                        n_cur_lv[i] = (((6'(i)) < n_cnt) ? ( n_bl[i] ) : ( n_last ));
                        n_cur_se[i] = (((6'(i)) < n_cnt) ? ( n_bs[i] ) : ( 1'b0 ));
                    end
                    n_bl  = 0;
                    n_bs  = 0;
                    n_cnt = 0;
                    n_oe  = 1;
                end else if (eop_done) begin
                    n_oe    = 0;
                    n_state = State_Idle;
                end else begin
                    // Underrun: hold the last level (the hub will see a
                    // stuff error / EOP, terminating the packet). In the
                    // first Sync cycle nothing is queued yet: keep the
                    // driver off (oe unchanged) so the packet starts with
                    // its SYNC instead of a word of J.
                    n_cur_lv = {SW{n_last}};
                    n_cur_se = 0;
                    n_oe     = oe;
                end
            end else begin
                if (n_phase == bit_div) begin
                    n_phase = 0;
                    if (n_cnt != 0) begin
                        n_cur_lv = {SW{n_bl[0]}};
                        n_cur_se = {SW{n_bs[0]}};
                        n_bl     = n_bl >> 1;
                        n_bs     = n_bs >> 1;
                        n_cnt    = n_cnt - 1;
                        n_oe     = 1;
                    end else if (eop_done) begin
                        n_oe    = 0;
                        n_state = State_Idle;
                    end
                end else begin
                    n_phase = n_phase + 1;
                end
            end
        end

        // ---------------- push / encode ----------------
        case (state)
            State_Idle: begin
                n_phase    = bit_div; // first bit goes out immediately
                n_cnt      = 0;
                n_bl       = 0;
                n_bs       = 0;
                n_eop_done = 0;
                n_oe       = 0;
                n_last     = 1; // idle = J
                n_ones     = 0;
                n_sync_idx = 0;
                n_half     = 0;
                if (v_r && i_tx_allowed && (i_opmode != OPMODE_NON_DRIVING)) begin
                    n_state = ((i_opmode == OPMODE_RAW) ? ( State_Raw ) : ( State_Sync ));
                end
            end
            State_Sync: begin
                if (n_cnt <= 6'd24) begin
                    // KJKJKJKJ (=0x55 as levels, K first) chunks; the last
                    // chunk ends with KK. FS: single chunk; HS: 4 chunks.
                    for (int i = 0; i < 8; i++) begin
                        n_bl[n_cnt + (6'(i))] = chunk[i];
                        n_bs[n_cnt + (6'(i))] = 1'b0;
                    end
                    n_cnt      = n_cnt + 6'd8;
                    n_last     = 0; // ends on K
                    n_ones     = 1; // final K-K is a one
                    n_sync_idx = sync_idx + 1;
                    if (last_chunk) begin
                        n_state = State_Data;
                    end
                end
            end
            State_Data: begin
                if (v_r && txready) begin
                    if (SW == 4) begin
                        n_half = ~half;
                    end
                    for (int i = 0; i < 8; i++) begin
                        // SW == 4: only the current nibble (4 bits) this clock
                        bi = ((SW == 4) ? ( ((3'((i % 4))) + (((half) ? ( 3'd4 ) : ( 3'd0 )))) ) : ( (3'(i)) ));
                        if ((SW != 4) || (i < 4)) begin
                            db = d_r[bi];
                            // NRZI: 1 = no transition, 0 = transition.
                            if (!db) begin
                                n_last = ~n_last;
                            end
                            n_bl[n_cnt] = n_last;
                            n_bs[n_cnt] = 1'b0;
                            n_cnt       = n_cnt + 1;
                            if (db) begin
                                n_ones = n_ones + 1;
                                if (n_ones == 3'd6) begin
                                    // Stuffed zero.
                                    n_last      = ~n_last;
                                    n_bl[n_cnt] = n_last;
                                    n_bs[n_cnt] = 1'b0;
                                    n_cnt       = n_cnt + 1;
                                    n_ones      = 0;
                                end
                            end else begin
                                n_ones = 0;
                            end
                        end
                    end
                end else if (!v_r && (n_cnt <= 6'd24)) begin
                    if (hs_mode) begin
                        // 0 then seven 1s: one transition, then hold.
                        n_last = ~n_last;
                        for (int i = 0; i < 8; i++) begin
                            n_bl[n_cnt + (6'(i))] = n_last;
                            n_bs[n_cnt + (6'(i))] = 1'b0;
                        end
                        n_cnt = n_cnt + 6'd8;
                    end else begin
                        n_bl[n_cnt]        = 1'b0;
                        n_bs[n_cnt]        = 1'b1;
                        n_bl[n_cnt + 6'd1] = 1'b0;
                        n_bs[n_cnt + 6'd1] = 1'b1;
                        n_bl[n_cnt + 6'd2] = 1'b1; // J
                        n_bs[n_cnt + 6'd2] = 1'b0;
                        n_cnt              = n_cnt + 6'd3;
                        n_last             = 1;
                    end
                    n_eop_done = 1;
                    n_state    = State_Drain;
                end
            end
            State_Raw: begin
                if (v_r && txready) begin
                    if (SW == 4) begin
                        // one nibble per clock, like Data (keeps the byte rate at one per 2 clocks)
                        n_half = ~half;
                        for (int i = 0; i < 4; i++) begin
                            n_bl[n_cnt + (6'(i))] = d_r[(3'(i)) + (((half) ? ( 3'd4 ) : ( 3'd0 )))];
                            n_bs[n_cnt + (6'(i))] = 1'b0;
                        end
                        n_cnt  = n_cnt + 6'd4;
                        n_last = ((half) ? ( d_r[7] ) : ( d_r[3] ));
                    end else begin
                        for (int i = 0; i < 8; i++) begin
                            n_bl[n_cnt + (6'(i))] = d_r[i];
                            n_bs[n_cnt + (6'(i))] = 1'b0;
                        end
                        n_cnt  = n_cnt + 6'd8;
                        n_last = d_r[7];
                    end
                end else if (!v_r) begin
                    n_eop_done = 1;
                    n_state    = State_Drain;
                end
            end
            State_Drain: begin
            end
        endcase
    end

    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            state    <= State_Idle;
            bl       <= 0;
            bs       <= 0;
            cnt      <= 0;
            phase    <= 0;
            last     <= 1;
            ones     <= 0;
            sync_idx <= 0;
            eop_done <= 0;
            cur_lv   <= '1;
            cur_se   <= 0;
            oe       <= 0;
            half     <= 0;
        end else begin
            state    <= n_state;
            bl       <= n_bl;
            bs       <= n_bs;
            cnt      <= n_cnt;
            phase    <= n_phase;
            last     <= n_last;
            ones     <= n_ones;
            sync_idx <= n_sync_idx;
            eop_done <= n_eop_done;
            cur_lv   <= n_cur_lv;
            cur_se   <= n_cur_se;
            oe       <= n_oe;
            half     <= n_half;
        end
    end

    // Level -> D+/D- with speed polarity (LS: J = D- high).
    always_comb begin
        for (int i = 0; i < SW; i++) begin
            o_dp[i] = ((cur_se[i]) ? ( 1'b0 ) : ( (((ls_mode) ? ( ~cur_lv[i] ) : ( cur_lv[i] ))) ));
            o_dn[i] = ((cur_se[i]) ? ( 1'b0 ) : ( (((ls_mode) ? ( cur_lv[i] ) : ( ~cur_lv[i] ))) ));
        end
    end

    always_comb o_oe        = oe;
    always_comb o_txready   = take;
    always_comb o_tx_active = state != State_Idle;
endmodule
//# sourceMappingURL=usb_phy_tx.sv.map
