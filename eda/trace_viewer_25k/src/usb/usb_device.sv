// SPDX-License-Identifier: BSL-1.0
// Copyright Kenta Ida 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          https://www.boost.org/LICENSE_1_0.txt)
/**
 * @file usb_device.veryl
 * @brief Minimal USB 2.0 device (peripheral) core on UTMI.
 *
 * What it does:
 *  - Bus state handling (USB 2.0 §7.1.7.5, §9.1): reset detection (SE0
 *    >= 2.5 us), HS detection handshake (Chirp K for 1.2 ms, then wait
 *    for the hub's K-J-K-J-K-J chirp, 2.5 us filtered), reversion to FS
 *    after 3 ms of HS idle to distinguish reset from suspend, suspend /
 *    resume. HS_CAPABLE = 0 skips the chirp (FS-only device).
 *  - Control endpoint 0 (§9.4): GET_DESCRIPTOR (device, configuration,
 *    string, device_qualifier, other_speed_configuration), SET_ADDRESS,
 *    SET/GET_CONFIGURATION, GET_STATUS, SET/CLEAR_FEATURE (ENDPOINT_HALT
 *    on EP1), SET/GET_INTERFACE, plus two vendor requests (0x01 IN: read
 *    i_vendor_status, 0x02 OUT: write wValue to o_vendor_reg, 0x20 IN with
 *    wIndex 7: the Microsoft OS 2.0 descriptor set announced by the BOS, so
 *    Windows binds WinUSB). Anything else is STALLed. IN data stages are chunked to 64 bytes with the
 *    trailing zero-length packet rule (§8.5.3.2).
 *  - Bulk loopback on EP1: OUT data is queued in a byte FIFO (BRAM) and
 *    returned on EP1 IN (64-byte packets at FS, 512 at HS). NAK when the
 *    FIFO cannot take a full packet / has nothing to send, PING
 *    (§8.5.1) is answered from the FIFO space, data toggles are tracked
 *    and retransmissions are handled by advancing only on ACK.
 *  - EP1_STREAM = 1: EP1 becomes a byte stream to the user (o_rx_* = the
 *    OUT data, i_tx_* = the IN data, valid/ready). IN packets are sent
 *    full (wMaxPacketSize) while data keeps coming; once the stream has
 *    been idle for STREAM_FLUSH_US the remainder goes out as a short
 *    packet, or as a zero-length packet if the last packet was full and
 *    nothing is left, so a host read ends exactly at a message boundary
 *    (message = bytes followed by a pause). The OUT side is the same
 *    FIFO as the loopback, drained by o_rx_*.
 *
 * Response timing: RxActive fall -> SIE (2 clocks) -> this core (1) ->
 * SIE TX (1) -> PHY, well inside the 6.5 (FS) / 192 (HS) bit-time
 * budget of §7.1.18; the PHY enforces the minimum gap.
 */



module UsbDevice
    import usb_pkg::*;
    import usb_desc_pkg::*;
#(
    parameter bit                   HS_CAPABLE        = 1       ,
    parameter int unsigned          CLK_PER_US        = 60      ,
    parameter logic        [16-1:0] VENDOR_ID         = 16'h1209,
    parameter logic        [16-1:0] PRODUCT_ID        = 16'h0001,
    parameter int unsigned          BULK_FIFO_DEPTH   = 4096    , // power of two, >= 2 x 512 (one packet is a guard band, see fifo_raddr)
    parameter bit                   BULK_IN_FULL_ONLY = 0       , // 1: answer IN with NAK until a full packet is queued (no short packets; test aid)
    parameter bit                   EP1_STREAM        = 0       , // 1: EP1 is a byte stream (o_rx_* / i_tx_*) instead of a loopback
    parameter int unsigned          STREAM_FLUSH_US   = 1000     // EP1_STREAM: idle time after which a partial IN packet / ZLP is sent
) (
    input var logic i_clk,
    input var logic i_rst,

    // ---- UTMI (to PHY or UlpiLink) ----
    output var logic [8-1:0] o_utmi_data_out  ,
    output var logic         o_utmi_txvalid   ,
    input  var logic         i_utmi_txready   ,
    input  var logic [8-1:0] i_utmi_data_in   ,
    input  var logic         i_utmi_rxactive  ,
    input  var logic         i_utmi_rxvalid   ,
    input  var logic         i_utmi_rxerror   ,
    input  var logic [2-1:0] i_utmi_linestate ,
    output var logic [2-1:0] o_utmi_opmode    ,
    output var logic [2-1:0] o_utmi_xcvrselect,
    output var logic         o_utmi_termselect,

    // ---- status ----
    output var logic          o_high_speed,
    output var logic          o_configured,
    output var logic          o_suspended ,
    output var logic          o_reset     , // pulse on bus reset
    output var logic [7-1:0]  o_address   ,
    output var logic [11-1:0] o_frame     ,
    output var logic          o_sof       ,

    // ---- vendor request scratch ----
    output var logic [16-1:0] o_vendor_reg   ,
    input  var logic [32-1:0] i_vendor_status,

    // ---- EP1 byte stream (EP1_STREAM = 1; idle otherwise) ----
    output var logic         o_rx_valid, // byte received on EP1 OUT
    output var logic [8-1:0] o_rx_data ,
    input  var logic         i_rx_ready,
    input  var logic         i_tx_valid, // byte to send on EP1 IN
    input  var logic [8-1:0] i_tx_data ,
    output var logic         o_tx_ready
);
    // =================================================================
    // Timers
    // =================================================================
    localparam int unsigned          T_2_5US = CLK_PER_US * 5 / 2;
    localparam int unsigned          T_200US = CLK_PER_US * 200;
    localparam int unsigned          T_CHIRP = CLK_PER_US * 1200;
    localparam int unsigned          T_2_5MS = CLK_PER_US * 2500;
    localparam int unsigned          T_3MS   = CLK_PER_US * 3000;
    localparam int unsigned          TW      = $clog2(T_3MS + 1);
    typedef logic        [TW-1:0] timer_t;

    // =================================================================
    // SIE
    // =================================================================
    logic [4-1:0]  rx_pid       ;
    logic          rx_token     ;
    logic          rx_sof       ;
    logic [7-1:0]  rx_addr      ;
    logic [4-1:0]  rx_endp      ;
    logic [11-1:0] rx_frame     ;
    logic          rx_data_start;
    logic          rx_data_valid;
    logic [8-1:0]  rx_data      ;
    logic          rx_data_end  ;
    logic          rx_data_ok   ;
    logic          rx_handshake ;
    logic [8-1:0]  sie_data_out ;
    logic          sie_txvalid  ;
    logic          tx_start     ;
    logic [4-1:0]  tx_pid       ;
    logic [10-1:0] tx_len       ;
    logic [8-1:0]  tx_data      ;
    logic [10-1:0] tx_idx       ;
    logic [10-1:0] tx_idx_next  ;
    logic          tx_busy      ;
    logic          tx_done      ;

    UsbSie u_sie (
        .i_clk           (i_clk          ),
        .i_rst           (i_rst          ),
        .i_utmi_data_in  (i_utmi_data_in ),
        .i_utmi_rxactive (i_utmi_rxactive),
        .i_utmi_rxvalid  (i_utmi_rxvalid ),
        .i_utmi_rxerror  (i_utmi_rxerror ),
        .o_utmi_data_out (sie_data_out   ),
        .o_utmi_txvalid  (sie_txvalid    ),
        .i_utmi_txready  (i_utmi_txready ),
        .o_rx_pid        (rx_pid         ),
        .o_rx_token      (rx_token       ),
        .o_rx_sof        (rx_sof         ),
        .o_rx_addr       (rx_addr        ),
        .o_rx_endp       (rx_endp        ),
        .o_rx_frame      (rx_frame       ),
        .o_rx_data_start (rx_data_start  ),
        .o_rx_data_valid (rx_data_valid  ),
        .o_rx_data       (rx_data        ),
        .o_rx_data_end   (rx_data_end    ),
        .o_rx_data_ok    (rx_data_ok     ),
        .o_rx_handshake  (rx_handshake   ),
        .i_tx_start      (tx_start       ),
        .i_tx_pid        (tx_pid         ),
        .i_tx_len        (tx_len         ),
        .i_tx_data       (tx_data        ),
        .o_tx_idx        (tx_idx         ),
        .o_tx_idx_next   (tx_idx_next    ),
        .o_tx_busy       (tx_busy        ),
        .o_tx_done       (tx_done        )
    );

    // =================================================================
    // Bus state / speed negotiation
    // =================================================================
    typedef enum logic [3-1:0] {
        Bus_FsIdle,
        Bus_ChirpK,
        Bus_ChirpWait,
        Bus_ResetWait,
        Bus_Hs,
        Bus_HsRevert,
        Bus_Suspended
    } Bus;

    Bus             bus        ;
    logic   [2-1:0] ls_d       ;
    timer_t         ls_timer   ; // duration of the current LineState
    timer_t         timer      ; // state timer
    timer_t         idle_timer ; // HS: SE0 without packets
    logic   [2-1:0] chirp_pairs;
    logic           chirp_k    ;
    logic           was_hs     ;
    logic           hs         ;
    logic           suspended  ;
    logic           reset_evt  ;
    logic           chirp_tx   ;

    logic [2-1:0] ls; always_comb ls = i_utmi_linestate;

    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            bus         <= Bus_FsIdle;
            ls_d        <= LINE_J;
            ls_timer    <= 0;
            timer       <= 0;
            idle_timer  <= 0;
            chirp_pairs <= 0;
            chirp_k     <= 0;
            was_hs      <= 0;
            hs          <= 0;
            suspended   <= 0;
            reset_evt   <= 0;
            chirp_tx    <= 0;
        end else begin
            reset_evt <= 0;
            ls_d      <= ls;
            if (ls != ls_d) begin
                ls_timer <= 0;
            end else if (ls_timer != (TW'(T_3MS))) begin
                ls_timer <= ls_timer + 1;
            end
            timer <= timer + 1;
            if ((ls == LINE_SE0) && !i_utmi_rxactive) begin
                if (idle_timer != (TW'(T_3MS))) begin
                    idle_timer <= idle_timer + 1;
                end
            end else begin
                idle_timer <= 0;
            end

            case (bus)
                Bus_FsIdle: begin
                    hs        <= 0;
                    suspended <= 0;
                    chirp_tx  <= 0;
                    if ((ls == LINE_SE0) && (ls_timer == (TW'(T_2_5US)))) begin
                        reset_evt <= 1;
                        timer     <= 0;
                        bus       <= ((HS_CAPABLE) ? ( Bus_ChirpK ) : ( Bus_ResetWait ));
                    end else if ((ls == LINE_J) && (ls_timer == (TW'(T_3MS)))) begin
                        was_hs    <= 0;
                        suspended <= 1;
                        bus       <= Bus_Suspended;
                    end
                end
                Bus_ChirpK: begin
                    chirp_tx <= 1;
                    if (timer == (TW'(T_CHIRP))) begin
                        chirp_tx    <= 0;
                        timer       <= 0;
                        chirp_pairs <= 0;
                        chirp_k     <= 0;
                        bus         <= Bus_ChirpWait;
                    end
                end
                Bus_ChirpWait: begin
                    // Hub answers with K-J pairs, each >= 40 us (TDCHBIT);
                    // accept a level once it has lasted 2.5 us (TFILT).
                    if ((ls == LINE_K) && (ls_timer == (TW'(T_2_5US)))) begin
                        chirp_k <= 1;
                    end
                    if ((ls == LINE_J) && (ls_timer == (TW'(T_2_5US))) && chirp_k) begin
                        chirp_k     <= 0;
                        chirp_pairs <= chirp_pairs + 1;
                        if (chirp_pairs == 2'd2) begin
                            hs         <= 1;
                            was_hs     <= 1;
                            idle_timer <= 0;
                            bus        <= Bus_Hs;
                        end
                    end
                    if (timer == (TW'(T_2_5MS))) begin
                        bus <= Bus_ResetWait; // no hub chirp: stay FS
                    end
                end
                Bus_ResetWait: begin
                    if (ls == LINE_J) begin
                        bus <= Bus_FsIdle;
                    end
                end
                Bus_Hs: begin
                    if (idle_timer == (TW'(T_3MS))) begin
                        // Reset or suspend: revert to FS terminations and look.
                        hs    <= 0;
                        timer <= 0;
                        bus   <= Bus_HsRevert;
                    end
                end
                Bus_HsRevert: begin
                    if (timer == (TW'(T_200US))) begin
                        if (ls == LINE_SE0) begin
                            reset_evt <= 1;
                            timer     <= 0;
                            bus       <= Bus_ChirpK;
                        end else begin
                            suspended <= 1;
                            bus       <= Bus_Suspended;
                        end
                    end
                end
                Bus_Suspended: begin
                    if ((ls == LINE_SE0) && (ls_timer == (TW'(T_2_5US)))) begin
                        reset_evt <= 1;
                        suspended <= 0;
                        timer     <= 0;
                        bus       <= ((HS_CAPABLE) ? ( Bus_ChirpK ) : ( Bus_ResetWait ));
                    end else if ((ls != LINE_K) && (ls_d == LINE_K) && (ls_timer == 0)) begin
                        // Resume signalling (K) ended.
                        suspended  <= 0;
                        hs         <= was_hs;
                        idle_timer <= 0;
                        bus        <= ((was_hs) ? ( Bus_Hs ) : ( Bus_FsIdle ));
                    end
                end
            endcase
        end
    end

    // Chirp K: HS transceiver, FS termination, raw mode, data 0x00.
    logic chirping         ; always_comb chirping          = bus == Bus_ChirpK;
    always_comb o_utmi_xcvrselect = (((hs || chirping || (bus == Bus_ChirpWait))) ? ( XCVR_HS ) : ( XCVR_FS ));
    always_comb o_utmi_termselect = !hs;
    always_comb o_utmi_opmode     = ((chirping) ? ( OPMODE_RAW ) : ( OPMODE_NORMAL ));

    // =================================================================
    // Bulk FIFO (EP1 OUT -> EP1 IN loopback)
    // =================================================================
    localparam int unsigned                      PTR_BITS = $clog2(BULK_FIFO_DEPTH) + 1;
    typedef logic        [PTR_BITS-1:0]       ptr_t   ;
    typedef logic        [(PTR_BITS - 1)-1:0] idx_t   ;

    logic [8-1:0] fifo_mem [BULK_FIFO_DEPTH];
    logic [8-1:0] fifo_q                    ;
    ptr_t         wr_ptr                    ;
    ptr_t         wr_tmp                    ;
    ptr_t         rd_ptr                    ; // EP1 IN read pointer (loopback: of fifo_mem, stream: of tx_mem)

    // EP1_STREAM: a second RAM carries the IN data (written by the user), the OUT data in
    // fifo_mem is drained by the user through o_rx_* (out_rd).
    logic        [8-1:0]       tx_mem     [BULK_FIFO_DEPTH];
    logic        [8-1:0]       tx_q                        ;
    ptr_t                      tx_wr                       ;
    ptr_t                      out_rd                      ;
    logic        [8-1:0]       rx_q                        ;
    logic                      rx_q_valid                  ;
    logic                      zlp_pend                    ; // last IN packet was full: a ZLP ends the message if nothing follows
    logic                      ep1_clear                   ; // pulse: SET_CONFIGURATION cleared the EP1 pointers
    localparam int unsigned               FLUSH_CLKS                   = CLK_PER_US * STREAM_FLUSH_US;
    localparam int unsigned               FLUSH_W                      = $clog2(FLUSH_CLKS + 1);
    logic        [FLUSH_W-1:0] idle_cnt                    ;
    logic                      flush                       ; always_comb flush                        = idle_cnt
        == (FLUSH_W'(FLUSH_CLKS));

    ptr_t in_wr     ; always_comb in_wr      = ((EP1_STREAM) ? ( tx_wr ) : ( wr_ptr )); // IN side write pointer
    ptr_t out_rp    ; always_comb out_rp     = ((EP1_STREAM) ? ( out_rd ) : ( rd_ptr )); // OUT side read pointer
    ptr_t fifo_count; always_comb fifo_count = in_wr - rd_ptr; // bytes queued for IN
    ptr_t fifo_space; always_comb fifo_space = (PTR_BITS'(BULK_FIFO_DEPTH)) - (wr_ptr - out_rp); // OUT space
    ptr_t out_count ; always_comb out_count  = wr_ptr - out_rp;
    ptr_t bulk_mps  ; always_comb bulk_mps   = ((hs) ? ( (PTR_BITS'(512)) ) : ( (PTR_BITS'(64)) ));
    logic in_full   ; always_comb in_full    = fifo_count >= bulk_mps;
    // IN packet available: loopback = anything queued; stream = a full packet, or (after the idle
    // time) the remainder / the terminating ZLP.
    logic in_send; always_comb in_send = ((EP1_STREAM) ? (
        (in_full || (flush && ((fifo_count != 0) || zlp_pend)))
    ) : (
        ((fifo_count != 0) && (!BULK_IN_FULL_ONLY || in_full))
    ));

    // =================================================================
    // Protocol engine
    // =================================================================
    typedef enum logic [3-1:0] {
        Ctrl_Idle,
        Ctrl_DataIn,
        Ctrl_StatusOut,
        Ctrl_StatusIn,
        Ctrl_Stall
    } Ctrl;
    typedef enum logic [2-1:0] {
        Expect_None,
        Expect_Setup,
        Expect_CtrlOut,
        Expect_BulkOut
    } Expect;
    typedef enum logic [2-1:0] {
        TxSrc_Rom,
        TxSrc_Small,
        TxSrc_Fifo
    } TxSrc;

    logic  [7-1:0]  dev_addr        ;
    logic  [7-1:0]  addr_pending    ;
    logic           addr_apply      ;
    logic           configured      ;
    logic  [11-1:0] frame           ;
    logic           sof             ;
    logic  [16-1:0] vendor_reg      ;
    logic           halt_in         ;
    logic           halt_out        ;
    logic           toggle_in       ; // EP1 IN next DATAx
    logic           toggle_out      ; // EP1 OUT expected DATAx
    Ctrl            ctrl            ;
    logic           ctrl_toggle     ; // EP0 IN next DATAx
    logic  [8-1:0]  ctrl_base       ;
    logic  [8-1:0]  ctrl_off        ;
    logic  [10-1:0] ctrl_remain     ;
    logic  [10-1:0] ctrl_chunk      ;
    logic           ctrl_zlp        ;
    logic           ctrl_other      ; // patch bDescriptorType -> OTHER_SPEED
    logic  [32-1:0] small_r         ;
    TxSrc           src             ;
    Expect          rx_expect       ;
    logic  [4-1:0]  expect_resp     ;
    logic           bulk_drop       ;
    logic  [8-1:0]  setup        [8];
    logic  [4-1:0]  setup_idx       ;
    logic           in_pending      ; // EP1 IN data sent, waiting for ACK
    ptr_t           in_len          ;
    logic           ctrl_pending    ; // EP0 IN data sent, waiting for ACK
    logic           status_in_tx    ; // status ZLP in flight
    logic           last_in_ep1     ; // which endpoint the pending IN belonged to


    // (EP1 stream logic that needs `configured` / `hs`: after the state declarations)
    logic tx_room   ; always_comb tx_room    = ((PTR_BITS'(BULK_FIFO_DEPTH)) - fifo_count) > bulk_mps;
    always_comb o_tx_ready = EP1_STREAM && configured && tx_room;
    logic tx_we     ; always_comb tx_we      = i_tx_valid && o_tx_ready;
    always_comb o_rx_valid = rx_q_valid;
    always_comb o_rx_data  = rx_q;
    // The read port is only enabled while a packet goes out (the write port is idle then):
    // the GW5A block RAM returns / stores a wrong byte when both ports hit the same address
    // in one cycle, which a free-running read (idle at rd_ptr, or at rd_ptr + previous
    // length) does whenever the next OUT packet lands there (seen on hardware as one random
    // byte per ~1 GB, always at a packet start). The first byte is fetched during the PID
    // cycle, before the payload starts.
    // Idle read address rd_ptr - 1 and an OUT guard band of one extra packet (fifo_space >= 2 x mps):
    // the mps slots behind rd_ptr are then never written, so the two block RAM ports can never hit
    // the same address in one cycle. On the GW5A such a collision (a free-running read of the slot
    // the first byte of an OUT packet is written to) corrupted the stored byte about once per GB,
    // invisible to both CRCs; with this arrangement 25 GB went through clean. The guard band costs
    // one packet of capacity, hence the 4096-byte default depth.
    ptr_t fifo_raddr; always_comb fifo_raddr = ((tx_busy) ? ( rd_ptr + (PTR_BITS'(tx_idx_next)) ) : ( rd_ptr - 1 ));
    logic fifo_ok   ; always_comb fifo_ok    = fifo_space >= (bulk_mps + bulk_mps);
    // Write in the cycle the byte arrives (address = current wr_tmp).
    logic fifo_we;

    always_ff @ (posedge i_clk) begin
        if (fifo_we) begin
            fifo_mem[wr_tmp[PTR_BITS - 2:0]] <= rx_data;
        end
        if (!EP1_STREAM && tx_busy) begin
            fifo_q <= fifo_mem[fifo_raddr[PTR_BITS - 2:0]];
        end
        // stream: the OUT drain reads below wr_ptr (never the slot being written) and only when
        // data is queued; the IN RAM is read exactly as the loopback FIFO
        if (EP1_STREAM && (!rx_q_valid || i_rx_ready) && (out_count != 0)) begin
            rx_q <= fifo_mem[out_rd[PTR_BITS - 2:0]];
        end
        if (tx_we) begin
            tx_mem[tx_wr[PTR_BITS - 2:0]] <= i_tx_data;
        end
        if (EP1_STREAM && tx_busy) begin
            tx_q <= tx_mem[fifo_raddr[PTR_BITS - 2:0]];
        end
    end
    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            rx_q_valid <= 0;
            idle_cnt   <= 0;
        end else begin
            if (!EP1_STREAM || !configured) begin
                rx_q_valid <= 0;
            end else if (!rx_q_valid || i_rx_ready) begin
                rx_q_valid <= out_count != 0;
            end
            if (tx_we || !configured) begin
                idle_cnt <= 0;
            end else if (!flush) begin
                idle_cnt <= idle_cnt + 1;
            end
        end
    end

    // Setup packet fields.
    logic [8-1:0]  bm_rt   ; always_comb bm_rt    = setup[0];
    logic [8-1:0]  b_req   ; always_comb b_req    = setup[1];
    logic [16-1:0] w_value ; always_comb w_value  = {setup[3], setup[2]};
    logic [16-1:0] w_index ; always_comb w_index  = {setup[5], setup[4]};
    logic [16-1:0] w_length; always_comb w_length = {setup[7], setup[6]};
    logic          req_in  ; always_comb req_in   = bm_rt[7];
    logic [2-1:0]  req_type; always_comb req_type = bm_rt[6:5];
    logic [5-1:0]  req_rcpt; always_comb req_rcpt = bm_rt[4:0];

    // Descriptor selection (GET_DESCRIPTOR).
    logic [8-1:0] desc_addr ;
    logic [8-1:0] desc_len  ;
    logic         desc_ok   ;
    logic         desc_other;
    always_comb begin
        desc_addr  = 0;
        desc_len   = 0;
        desc_ok    = 0;
        desc_other = 0;
        case (w_value[15:8])
            8'h01: begin
                desc_addr = DEV_ADDR;
                desc_len  = DEV_LEN;
                desc_ok   = 1;
            end
            8'h02: begin
                desc_addr = ((hs) ? ( CFG_HS_ADDR ) : ( CFG_FS_ADDR ));
                desc_len  = CFG_FS_LEN;
                desc_ok   = 1;
            end
            8'h03: begin
                case (w_value[7:0])
                    8'h00: begin
                        desc_addr = STR0_ADDR;
                        desc_len  = STR0_LEN;
                        desc_ok   = 1;
                    end
                    8'h01: begin
                        desc_addr = STR1_ADDR;
                        desc_len  = STR1_LEN;
                        desc_ok   = 1;
                    end
                    8'h02: begin
                        desc_addr = STR2_ADDR;
                        desc_len  = STR2_LEN;
                        desc_ok   = 1;
                    end
                    8'h03: begin
                        desc_addr = STR3_ADDR;
                        desc_len  = STR3_LEN;
                        desc_ok   = 1;
                    end
                    default: begin
                    end
                endcase
            end
            8'h06: begin
                desc_addr = QUAL_ADDR;
                desc_len  = QUAL_LEN;
                desc_ok   = HS_CAPABLE;
            end
            8'h07: begin
                desc_addr  = ((hs) ? ( CFG_FS_ADDR ) : ( CFG_HS_ADDR ));
                desc_len   = CFG_FS_LEN;
                desc_ok    = HS_CAPABLE;
                desc_other = 1;
            end
            8'h0F: begin // BOS (Microsoft OS 2.0 platform capability)
                desc_addr = BOS_ADDR;
                desc_len  = BOS_LEN;
                desc_ok   = 1;
            end
            default: begin
            end
        endcase
    end

    // Served length = min(len, wLength); ZLP needed when shorter than
    // wLength and a multiple of 64.
    function automatic logic [10-1:0] served_len(
        input var logic [10-1:0] len ,
        input var logic [16-1:0] wlen
    ) ;
        return ((({6'b0, len} < wlen)) ? ( len ) : ( wlen[9:0] ));
    endfunction

    logic addr_match; always_comb addr_match = rx_addr == dev_addr;

    // TX payload source mux.
    logic [8-1:0] rom_addr; always_comb rom_addr = ctrl_base + tx_idx[7:0];
    logic [8-1:0] rom_data;
    UsbDescriptorRom #(
        .VENDOR_ID  (VENDOR_ID ),
        .PRODUCT_ID (PRODUCT_ID)
    ) u_rom (
        .i_addr (rom_addr),
        .o_data (rom_data)
    );
    always_comb begin
        case (src)
            TxSrc_Rom: begin
                tx_data = (((ctrl_other && (ctrl_off == 0) && (tx_idx == 10'd1))) ? ( 8'h07 ) : ( rom_data ));
            end
            TxSrc_Small: begin
                case (tx_idx[1:0])
                    2'd0   : tx_data = small_r[7:0];
                    2'd1   : tx_data = small_r[15:8];
                    2'd2   : tx_data = small_r[23:16];
                    default: tx_data = small_r[31:24];
                endcase
            end
            default: begin
                tx_data = ((EP1_STREAM) ? ( tx_q ) : ( fifo_q ));
            end
        endcase
    end

    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            dev_addr     <= 0;
            addr_pending <= 0;
            addr_apply   <= 0;
            configured   <= 0;
            frame        <= 0;
            sof          <= 0;
            vendor_reg   <= 0;
            halt_in      <= 0;
            halt_out     <= 0;
            toggle_in    <= 0;
            toggle_out   <= 0;
            ctrl         <= Ctrl_Idle;
            ctrl_toggle  <= 0;
            ctrl_base    <= 0;
            ctrl_off     <= 0;
            ctrl_remain  <= 0;
            ctrl_chunk   <= 0;
            ctrl_zlp     <= 0;
            ctrl_other   <= 0;
            small_r      <= 0;
            src          <= TxSrc_Rom;
            rx_expect    <= Expect_None;
            expect_resp  <= PID_ACK;
            bulk_drop    <= 0;
            setup_idx    <= 0;
            in_pending   <= 0;
            in_len       <= 0;
            ctrl_pending <= 0;
            status_in_tx <= 0;
            last_in_ep1  <= 0;
            wr_ptr       <= 0;
            wr_tmp       <= 0;
            rd_ptr       <= 0;
            zlp_pend     <= 0;
            ep1_clear    <= 0;
            tx_start     <= 0;
            tx_pid       <= 0;
            tx_len       <= 0;
        end else begin
            sof       <= 0;
            tx_start  <= 0;
            ep1_clear <= 0;

            if (reset_evt) begin
                dev_addr     <= 0;
                addr_apply   <= 0;
                configured   <= 0;
                halt_in      <= 0;
                halt_out     <= 0;
                toggle_in    <= 0;
                toggle_out   <= 0;
                ctrl         <= Ctrl_Idle;
                rx_expect    <= Expect_None;
                in_pending   <= 0;
                ctrl_pending <= 0;
                status_in_tx <= 0;
                wr_ptr       <= 0;
                wr_tmp       <= 0;
                rd_ptr       <= 0;
                zlp_pend     <= 0;
            end

            // ---------------- SOF ----------------
            if (rx_sof) begin
                frame <= rx_frame;
                sof   <= 1;
            end

            // ---------------- tokens ----------------
            // Any token (ours or another device's: the hub repeats all downstream traffic) ends the
            // transaction we may still be waiting on. A handshake is only ours if it directly follows our
            // data packet; otherwise the host's ACK to another device on the hub would be taken for the
            // missing ACK of our packet, advancing rd_ptr / the toggle and losing that packet and the
            // next one (seen on hardware: 1024 bytes vanishing while the host polled the FTDI debugger).
            if (rx_token) begin
                in_pending   <= 0;
                ctrl_pending <= 0;
            end
            if (rx_token && addr_match) begin
                in_pending   <= 0;
                ctrl_pending <= 0;
                rx_expect    <= Expect_None;
                case (rx_pid) inside
                    PID_SETUP: begin
                        if (rx_endp == 0) begin
                            rx_expect   <= Expect_Setup;
                            setup_idx   <= 0;
                            ctrl        <= Ctrl_Idle;
                            expect_resp <= PID_ACK;
                        end
                    end
                    PID_OUT: begin
                        if (rx_endp == 0) begin
                            rx_expect   <= Expect_CtrlOut;
                            expect_resp <= ((ctrl == Ctrl_Stall) ? ( PID_STALL ) : ( PID_ACK ));
                        end else if (rx_endp == 4'd1) begin
                            rx_expect   <= Expect_BulkOut;
                            wr_tmp      <= wr_ptr;
                            expect_resp <= (((!configured || halt_out)) ? (
                                PID_STALL
                            ) : (
                                (((fifo_ok) ? ( PID_ACK ) : ( PID_NAK )))
                            ));
                        end
                    end
                    PID_IN: begin
                        if (rx_endp == 0) begin
                            last_in_ep1 <= 0;
                            case (ctrl)
                                Ctrl_DataIn: begin
                                    if ((ctrl_remain == 0) && !ctrl_zlp) begin
                                        tx_pid <= PID_NAK;
                                    end else begin
                                        ctrl_chunk   <= ((ctrl_remain >= 10'd64) ? ( 10'd64 ) : ( ctrl_remain ));
                                        tx_pid       <= ((ctrl_toggle) ? ( PID_DATA1 ) : ( PID_DATA0 ));
                                        tx_len       <= ((ctrl_remain >= 10'd64) ? ( 10'd64 ) : ( ctrl_remain ));
                                        ctrl_pending <= 1;
                                    end
                                    tx_start <= 1;
                                end
                                Ctrl_StatusIn: begin
                                    tx_pid       <= PID_DATA1;
                                    tx_len       <= 0;
                                    tx_start     <= 1;
                                    status_in_tx <= 1;
                                end
                                Ctrl_Stall: begin
                                    tx_pid   <= PID_STALL;
                                    tx_start <= 1;
                                end
                                default: begin
                                    tx_pid   <= PID_NAK;
                                    tx_start <= 1;
                                end
                            endcase
                        end else if (rx_endp == 4'd1) begin
                            last_in_ep1 <= 1;
                            if (!configured || halt_in) begin
                                tx_pid   <= PID_STALL;
                                tx_start <= 1;
                            end else if (in_send) begin
                                in_len     <= ((in_full) ? ( bulk_mps ) : ( fifo_count )); // 0 = ZLP (stream)
                                tx_pid     <= ((toggle_in) ? ( PID_DATA1 ) : ( PID_DATA0 ));
                                tx_len     <= ((in_full) ? ( bulk_mps[9:0] ) : ( fifo_count[9:0] ));
                                src        <= TxSrc_Fifo;
                                in_pending <= 1;
                                tx_start   <= 1;
                            end else begin
                                tx_pid   <= PID_NAK;
                                tx_start <= 1;
                            end
                        end
                    end
                    PID_PING: begin
                        if (rx_endp == 0) begin
                            tx_pid   <= PID_ACK;
                            tx_start <= 1;
                        end else if (rx_endp == 4'd1) begin
                            tx_pid   <= (((configured && !halt_out && (fifo_ok))) ? ( PID_ACK ) : ( PID_NAK ));
                            tx_start <= 1;
                        end
                    end
                    default: begin
                    end
                endcase
            end

            // ---------------- handshakes ----------------
            if (rx_handshake && (rx_pid == PID_ACK)) begin
                if (in_pending && last_in_ep1) begin
                    rd_ptr     <= rd_ptr + in_len;
                    toggle_in  <= ~toggle_in;
                    in_pending <= 0;
                    zlp_pend   <= in_len == bulk_mps;
                end
                if (ctrl_pending && !last_in_ep1) begin
                    ctrl_pending <= 0;
                    ctrl_toggle  <= ~ctrl_toggle;
                    if (ctrl_remain == 0) begin
                        ctrl_zlp <= 0; // the ZLP was acknowledged
                        ctrl     <= Ctrl_StatusOut;
                    end else begin
                        ctrl_remain <= ctrl_remain - ctrl_chunk;
                        ctrl_base   <= ctrl_base + ctrl_chunk[7:0];
                        ctrl_off    <= ctrl_off + ctrl_chunk[7:0];
                        if ((ctrl_remain - ctrl_chunk == 0) && !ctrl_zlp) begin
                            ctrl <= Ctrl_StatusOut;
                        end
                    end
                end
            end

            // ---------------- status IN complete ----------------
            if (tx_done && status_in_tx) begin
                status_in_tx <= 0;
                ctrl         <= Ctrl_Idle;
                if (addr_apply) begin
                    dev_addr   <= addr_pending;
                    addr_apply <= 0;
                end
            end

            // ---------------- data packets ----------------
            if (rx_data_start) begin
                bulk_drop <= rx_pid[3] != toggle_out; // repeated packet
                if ((rx_expect == Expect_Setup) && (rx_pid != PID_DATA0)) begin
                    rx_expect <= Expect_None;
                end
            end
            if (rx_data_valid) begin
                case (rx_expect)
                    Expect_Setup: begin
                        if (setup_idx < 4'd8) begin
                            setup[setup_idx[2:0]] <= rx_data;
                            setup_idx             <= setup_idx + 1;
                        end else begin
                            setup_idx <= 4'd15; // too long -> ignore
                        end
                    end
                    Expect_BulkOut: begin
                        if ((expect_resp == PID_ACK) && !bulk_drop) begin
                            wr_tmp <= wr_tmp + 1;
                        end
                    end
                    default: begin
                    end
                endcase
            end
            if (rx_data_end) begin
                case (rx_expect)
                    Expect_Setup: begin
                        if (rx_data_ok && (setup_idx == 4'd8)) begin
                            tx_pid      <= PID_ACK;
                            tx_start    <= 1;
                            ctrl_toggle <= 1;
                            ctrl_other  <= 0;
                            ctrl_off    <= 0;
                            ctrl_zlp    <= 0;
                            src         <= TxSrc_Small;
                            // Default: unsupported -> STALL.
                            ctrl <= Ctrl_Stall;
                            if (req_type == 2'b00) begin
                                case (b_req)
                                    8'h00: begin // GET_STATUS
                                        if (req_in && (w_length == 16'd2)) begin
                                            small_r <= 0;
                                            if ((req_rcpt == 5'd2) && (w_index[3:0] == 4'd1)) begin
                                                small_r[0] <= ((w_index[7]) ? ( halt_in ) : ( halt_out ));
                                            end
                                            ctrl_remain <= 10'd2;
                                            ctrl        <= ((w_length == 0) ? ( Ctrl_StatusIn ) : ( Ctrl_DataIn ));
                                        end
                                    end
                                    8'h01, 8'h03: begin // CLEAR_FEATURE / SET_FEATURE
                                        if ((req_rcpt == 5'd2) && (w_value == 16'd0) && (w_index[3:0] == 4'd1)) begin
                                            if (w_index[7]) begin
                                                halt_in <= b_req == 8'h03;
                                                if (b_req == 8'h01) begin
                                                    toggle_in <= 0;
                                                end
                                            end else begin
                                                halt_out <= b_req == 8'h03;
                                                if (b_req == 8'h01) begin
                                                    toggle_out <= 0;
                                                end
                                            end
                                            ctrl <= Ctrl_StatusIn;
                                        end else if ((req_rcpt == 5'd0) && (w_value == 16'd1)) begin
                                            ctrl <= Ctrl_StatusIn; // DEVICE_REMOTE_WAKEUP: accepted, ignored
                                        end
                                    end
                                    8'h05: begin // SET_ADDRESS
                                        addr_pending <= w_value[6:0];
                                        addr_apply   <= 1;
                                        ctrl         <= Ctrl_StatusIn;
                                    end
                                    8'h06: begin // GET_DESCRIPTOR
                                        if (req_in && desc_ok) begin
                                            src         <= TxSrc_Rom;
                                            ctrl_base   <= desc_addr;
                                            ctrl_other  <= desc_other;
                                            ctrl_remain <= served_len({2'b0, desc_len}, w_length);
                                            ctrl_zlp    <= ({8'b0, desc_len} < w_length) && (desc_len[5:0] == 6'd0);
                                            ctrl        <= ((w_length == 0) ? ( Ctrl_StatusIn ) : ( Ctrl_DataIn ));
                                        end
                                    end
                                    8'h08: begin // GET_CONFIGURATION
                                        if (req_in) begin
                                            small_r     <= {31'b0, configured};
                                            ctrl_remain <= served_len(10'd1, w_length);
                                            ctrl        <= ((w_length == 0) ? ( Ctrl_StatusIn ) : ( Ctrl_DataIn ));
                                        end
                                    end
                                    8'h09: begin // SET_CONFIGURATION
                                        if (w_value[7:0] <= 8'd1) begin
                                            configured <= w_value[0];
                                            halt_in    <= 0;
                                            halt_out   <= 0;
                                            toggle_in  <= 0;
                                            toggle_out <= 0;
                                            wr_ptr     <= 0;
                                            rd_ptr     <= 0;
                                            zlp_pend   <= 0;
                                            ep1_clear  <= 1;
                                            ctrl       <= Ctrl_StatusIn;
                                        end
                                    end
                                    8'h0A: begin // GET_INTERFACE
                                        if (req_in && configured && (w_index[7:0] == 8'd0)) begin
                                            small_r     <= 0;
                                            ctrl_remain <= served_len(10'd1, w_length);
                                            ctrl        <= ((w_length == 0) ? ( Ctrl_StatusIn ) : ( Ctrl_DataIn ));
                                        end
                                    end
                                    8'h0B: begin // SET_INTERFACE
                                        if (configured && (w_index[7:0] == 8'd0) && (w_value[7:0] == 8'd0)) begin
                                            toggle_in  <= 0;
                                            toggle_out <= 0;
                                            ctrl       <= Ctrl_StatusIn;
                                        end
                                    end
                                    default: begin
                                    end
                                endcase
                            end else if (req_type == 2'b10) begin
                                case (b_req) inside
                                    8'h01: begin // vendor IN: status word
                                        if (req_in) begin
                                            small_r     <= i_vendor_status;
                                            ctrl_remain <= served_len(10'd4, w_length);
                                            ctrl        <= ((w_length == 0) ? ( Ctrl_StatusIn ) : ( Ctrl_DataIn ));
                                        end
                                    end
                                    8'h02: begin // vendor OUT: write scratch register
                                        if (!req_in && (w_length == 0)) begin
                                            vendor_reg <= w_value;
                                            ctrl       <= Ctrl_StatusIn;
                                        end
                                    end
                                    MS_VENDOR_CODE: begin // Microsoft OS 2.0 descriptor set (wIndex 7), from the BOS vendor code
                                        if (req_in && (w_index == 16'd7)) begin
                                            src         <= TxSrc_Rom;
                                            ctrl_base   <= MSOS_ADDR;
                                            ctrl_other  <= 0;
                                            ctrl_remain <= served_len({2'b0, MSOS_LEN}, w_length);
                                            ctrl_zlp    <= ({8'b0, MSOS_LEN} < w_length) && (MSOS_LEN[5:0] == 6'd0);
                                            ctrl        <= ((w_length == 0) ? ( Ctrl_StatusIn ) : ( Ctrl_DataIn ));
                                        end
                                    end
                                    default: begin
                                    end
                                endcase
                            end
                        end
                    end
                    Expect_CtrlOut: begin
                        if (rx_data_ok) begin
                            tx_pid   <= expect_resp;
                            tx_start <= 1;
                            if ((expect_resp == PID_ACK) && (ctrl == Ctrl_StatusOut)) begin
                                ctrl <= Ctrl_Idle;
                            end
                        end
                    end
                    Expect_BulkOut: begin
                        if (rx_data_ok) begin
                            tx_pid   <= expect_resp;
                            tx_start <= 1;
                            if ((expect_resp == PID_ACK) && !bulk_drop) begin
                                wr_ptr     <= wr_tmp;
                                toggle_out <= ~toggle_out;
                            end
                        end
                    end
                    default: begin
                    end
                endcase
                rx_expect <= Expect_None;
            end
        end
    end

    always_comb fifo_we = rx_data_valid && (rx_expect == Expect_BulkOut) && (expect_resp == PID_ACK) && !bulk_drop;

    // EP1 stream pointers, cleared with wr_ptr / rd_ptr (bus reset, SET_CONFIGURATION)
    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            tx_wr  <= 0;
            out_rd <= 0;
        end else if (reset_evt || ep1_clear) begin
            tx_wr  <= 0;
            out_rd <= 0;
        end else if (configured) begin
            if (tx_we) begin
                tx_wr <= tx_wr + 1;
            end
            if ((!rx_q_valid || i_rx_ready) && (out_count != 0)) begin
                out_rd <= out_rd + 1;
            end
        end
    end

    always_comb o_high_speed = hs;
    always_comb o_configured = configured;
    always_comb o_suspended  = suspended;
    always_comb o_reset      = reset_evt;
    always_comb o_address    = dev_addr;
    always_comb o_frame      = frame;
    always_comb o_sof        = sof;
    always_comb o_vendor_reg = vendor_reg;

    // Chirp K drive: the SIE is idle during the chirp, so the raw byte
    // stream (0x00 = K in OpMode RAW) is injected here.
    always_comb o_utmi_txvalid  = sie_txvalid || chirp_tx;
    always_comb o_utmi_data_out = ((chirp_tx) ? ( 8'h00 ) : ( sie_data_out ));
endmodule
//# sourceMappingURL=usb_device.sv.map
