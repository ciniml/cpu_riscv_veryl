// SPDX-License-Identifier: BSL-1.0
// Copyright Kenta Ida 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          https://www.boost.org/LICENSE_1_0.txt)
/**
 * @file usb_sie.veryl
 * @brief Serial Interface Engine: packet layer between UTMI and the
 *        device protocol engine (USB 2.0 §8.3 - §8.4).
 *
 * RX: classifies the PID (with the {~pid, pid} check), parses tokens
 * (CRC5 residual check, §8.3.5.1), streams DATAx payload bytes with the
 * trailing CRC16 stripped (2-byte delay line) and validates the CRC16
 * residual (§8.3.5.2), and reports handshakes. Packet end is taken from
 * RxActive falling and evaluated one cycle later so that a byte
 * delivered in the same cycle as the EOP is counted.
 *
 * TX: sends a handshake (PID only) or a DATAx packet (PID + payload +
 * CRC16). Payload bytes are fetched by index: o_tx_idx is the index of
 * the byte currently on the bus, o_tx_idx_next the index that will be
 * needed in the next cycle (use it as the address of a synchronous RAM).
 */


module UsbSie
    import usb_pkg::*;
(
    input var logic i_clk,
    input var logic i_rst,

    // ---- UTMI ----
    input  var logic [8-1:0] i_utmi_data_in ,
    input  var logic         i_utmi_rxactive,
    input  var logic         i_utmi_rxvalid ,
    input  var logic         i_utmi_rxerror ,
    output var logic [8-1:0] o_utmi_data_out,
    output var logic         o_utmi_txvalid ,
    input  var logic         i_utmi_txready ,

    // ---- decoded RX ----
    output var logic [4-1:0]  o_rx_pid       , // valid with any of the pulses below
    output var logic          o_rx_token     , // OUT/IN/SETUP/PING token (CRC5 ok)
    output var logic          o_rx_sof       ,
    output var logic [7-1:0]  o_rx_addr      ,
    output var logic [4-1:0]  o_rx_endp      ,
    output var logic [11-1:0] o_rx_frame     ,
    output var logic          o_rx_data_start, // DATAx PID seen
    output var logic          o_rx_data_valid, // payload byte (CRC excluded)
    output var logic [8-1:0]  o_rx_data      ,
    output var logic          o_rx_data_end  , // DATAx packet finished
    output var logic          o_rx_data_ok   , // with o_rx_data_end: CRC16 ok, no RxError
    output var logic          o_rx_handshake ,

    // ---- TX ----
    input  var logic          i_tx_start   , // pulse; ignored while busy
    input  var logic [4-1:0]  i_tx_pid     ,
    input  var logic [10-1:0] i_tx_len     , // payload bytes (DATAx only)
    input  var logic [8-1:0]  i_tx_data    , // payload byte o_tx_idx
    output var logic [10-1:0] o_tx_idx     ,
    output var logic [10-1:0] o_tx_idx_next,
    output var logic          o_tx_busy    ,
    output var logic          o_tx_done     // pulse after the last byte is accepted
);
    // -----------------------------------------------------------------
    // RX
    // -----------------------------------------------------------------
    typedef enum logic [2-1:0] {
        RxKind_None,
        RxKind_Token,
        RxKind_Data,
        RxKind_Handshake
    } RxKind;

    logic           rxactive_d;
    logic           rx_end    ; // one cycle after RxActive fell
    logic  [11-1:0] rx_count  ;
    RxKind          rx_kind   ;
    logic  [4-1:0]  rx_pid    ;
    logic           rx_err    ;
    logic  [8-1:0]  rx_b1     ;
    logic  [8-1:0]  rx_b2     ;
    logic  [16-1:0] rx_crc16  ;
    logic           rx_token  ;
    logic           rx_sof    ;
    logic           rx_dstart ;
    logic           rx_dvalid ;
    logic  [8-1:0]  rx_dbyte  ;
    logic           rx_dend   ;
    logic           rx_dok    ;
    logic           rx_hs     ;

    logic         pid_ok   ; always_comb pid_ok    = i_utmi_data_in[7:4] == ~i_utmi_data_in[3:0];
    logic [4-1:0] pid_in   ; always_comb pid_in    = i_utmi_data_in[3:0];
    logic         is_token ; always_comb is_token  = (pid_in[1:0] == 2'b01) || (pid_in == PID_PING); // PING is a 'special' PID but token-shaped
    logic         is_data  ; always_comb is_data   = pid_in[1:0] == 2'b11;
    logic         is_hshake; always_comb is_hshake = pid_in[1:0] == 2'b10;

    // CRC5 residual over the 16 token bits (11 payload + 5 CRC).
    function automatic logic [5-1:0] crc5_residual(
        input var logic [16-1:0] d
    ) ;
        logic [5-1:0] c;
        c = CRC5_INIT;
        for (int i = 0; i < 16; i++) begin
            c = crc5_bit(c, d[i]);
        end
        return c;
    endfunction
    logic [16-1:0] tok_field; always_comb tok_field = {rx_b2, rx_b1};
    logic          crc5_ok  ; always_comb crc5_ok   = crc5_residual(tok_field) == CRC5_RESIDUAL;

    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            rxactive_d <= 0;
            rx_end     <= 0;
            rx_count   <= 0;
            rx_kind    <= RxKind_None;
            rx_pid     <= 0;
            rx_err     <= 0;
            rx_b1      <= 0;
            rx_b2      <= 0;
            rx_crc16   <= CRC16_INIT;
            rx_token   <= 0;
            rx_sof     <= 0;
            rx_dstart  <= 0;
            rx_dvalid  <= 0;
            rx_dbyte   <= 0;
            rx_dend    <= 0;
            rx_dok     <= 0;
            rx_hs      <= 0;
        end else begin
            rxactive_d <= i_utmi_rxactive;
            rx_end     <= rxactive_d && !i_utmi_rxactive;
            rx_token   <= 0;
            rx_sof     <= 0;
            rx_dstart  <= 0;
            rx_dvalid  <= 0;
            rx_dend    <= 0;
            rx_hs      <= 0;

            if (i_utmi_rxactive && !rxactive_d) begin
                rx_count <= 0;
                rx_kind  <= RxKind_None;
                rx_err   <= 0;
                rx_crc16 <= CRC16_INIT;
            end
            if (i_utmi_rxerror) begin
                rx_err <= 1;
            end
            if (i_utmi_rxvalid) begin
                if (rx_count == 0) begin
                    rx_pid <= pid_in;
                    if (!pid_ok) begin
                        rx_err  <= 1;
                        rx_kind <= RxKind_None;
                    end else if (is_token) begin
                        rx_kind <= RxKind_Token;
                    end else if (is_data) begin
                        rx_kind   <= RxKind_Data;
                        rx_dstart <= 1;
                    end else if (is_hshake) begin
                        rx_kind <= RxKind_Handshake;
                    end else begin
                        rx_kind <= RxKind_None; // PRE/SPLIT: not supported
                    end
                end else begin
                    // Two-byte delay line: emit byte k-2 when byte k arrives.
                    if (rx_count >= 11'd3) begin
                        rx_dvalid <= rx_kind == RxKind_Data;
                        rx_dbyte  <= rx_b1;
                    end
                    rx_b1    <= rx_b2;
                    rx_b2    <= i_utmi_data_in;
                    rx_crc16 <= crc16_byte(rx_crc16, i_utmi_data_in);
                end
                if (rx_count != 11'h7FF) begin
                    rx_count <= rx_count + 1;
                end
            end
            if (rx_end && !rx_err) begin
                case (rx_kind)
                    RxKind_Token: begin
                        if ((rx_count == 11'd3) && crc5_ok) begin
                            if (rx_pid == PID_SOF) begin
                                rx_sof <= 1;
                            end else begin
                                rx_token <= 1;
                            end
                        end
                    end
                    RxKind_Data: begin
                        rx_dend <= 1;
                        rx_dok  <= (rx_count >= 11'd3) && (rx_crc16 == CRC16_RESIDUAL);
                    end
                    RxKind_Handshake: begin
                        rx_hs <= rx_count == 11'd1;
                    end
                    default: begin
                    end
                endcase
            end else if (rx_end && (rx_kind == RxKind_Data)) begin
                rx_dend <= 1;
                rx_dok  <= 0;
            end
        end
    end

    always_comb o_rx_pid        = rx_pid;
    always_comb o_rx_token      = rx_token;
    always_comb o_rx_sof        = rx_sof;
    always_comb o_rx_addr       = tok_field[6:0];
    always_comb o_rx_endp       = tok_field[10:7];
    always_comb o_rx_frame      = tok_field[10:0];
    always_comb o_rx_data_start = rx_dstart;
    always_comb o_rx_data_valid = rx_dvalid;
    always_comb o_rx_data       = rx_dbyte;
    always_comb o_rx_data_end   = rx_dend;
    always_comb o_rx_data_ok    = rx_dok;
    always_comb o_rx_handshake  = rx_hs;

    // -----------------------------------------------------------------
    // TX
    // -----------------------------------------------------------------
    typedef enum logic [3-1:0] {
        TxState_Idle,
        TxState_Pid,
        TxState_Payload,
        TxState_CrcLo,
        TxState_CrcHi
    } TxState;

    TxState          tx_state;
    logic   [4-1:0]  tx_pid  ;
    logic   [10-1:0] tx_len  ;
    logic   [10-1:0] tx_idx  ;
    logic   [16-1:0] tx_crc  ;
    logic            tx_done ;

    logic          tx_is_data; always_comb tx_is_data = tx_pid[1:0] == 2'b11;
    logic [16-1:0] tx_crc_out; always_comb tx_crc_out = ~tx_crc;

    logic         txvalid ;
    logic [8-1:0] data_out;
    always_comb begin
        case (tx_state)
            TxState_Pid: begin
                txvalid  = 1;
                data_out = pid_byte(tx_pid);
            end
            TxState_Payload: begin
                txvalid  = 1;
                data_out = i_tx_data;
            end
            TxState_CrcLo: begin
                txvalid  = 1;
                data_out = tx_crc_out[7:0];
            end
            TxState_CrcHi: begin
                txvalid  = 1;
                data_out = tx_crc_out[15:8];
            end
            default: begin
                txvalid  = 0;
                data_out = 0;
            end
        endcase
    end

    logic          accept     ; always_comb accept      = txvalid && i_utmi_txready;
    logic          payload_acc; always_comb payload_acc = accept && (tx_state == TxState_Payload);
    logic [10-1:0] idx_next   ; always_comb idx_next    = ((payload_acc) ? ( tx_idx + 1 ) : ( tx_idx ));

    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            tx_state <= TxState_Idle;
            tx_pid   <= 0;
            tx_len   <= 0;
            tx_idx   <= 0;
            tx_crc   <= CRC16_INIT;
            tx_done  <= 0;
        end else begin
            tx_done <= 0;
            case (tx_state)
                TxState_Idle: begin
                    if (i_tx_start) begin
                        tx_pid   <= i_tx_pid;
                        tx_len   <= i_tx_len;
                        tx_idx   <= 0;
                        tx_crc   <= CRC16_INIT;
                        tx_state <= TxState_Pid;
                    end
                end
                TxState_Pid: begin
                    if (accept) begin
                        if (!tx_is_data) begin
                            tx_state <= TxState_Idle;
                            tx_done  <= 1;
                        end else if (tx_len == 0) begin
                            tx_state <= TxState_CrcLo;
                        end else begin
                            tx_state <= TxState_Payload;
                        end
                    end
                end
                TxState_Payload: begin
                    if (accept) begin
                        tx_crc <= crc16_byte(tx_crc, i_tx_data);
                        tx_idx <= tx_idx + 1;
                        if (tx_idx + 1 == tx_len) begin
                            tx_state <= TxState_CrcLo;
                        end
                    end
                end
                TxState_CrcLo: begin
                    if (accept) begin
                        tx_state <= TxState_CrcHi;
                    end
                end
                TxState_CrcHi: begin
                    if (accept) begin
                        tx_state <= TxState_Idle;
                        tx_done  <= 1;
                    end
                end
            endcase
        end
    end

    always_comb o_utmi_txvalid  = txvalid;
    always_comb o_utmi_data_out = data_out;
    always_comb o_tx_idx        = tx_idx;
    always_comb o_tx_idx_next   = idx_next;
    always_comb o_tx_busy       = tx_state != TxState_Idle;
    always_comb o_tx_done       = tx_done;
endmodule
//# sourceMappingURL=usb_sie.sv.map
