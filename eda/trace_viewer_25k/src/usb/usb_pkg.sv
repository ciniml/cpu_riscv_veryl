// SPDX-License-Identifier: BSL-1.0
// Copyright Kenta Ida 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          https://www.boost.org/LICENSE_1_0.txt)
/**
 * @file usb_pkg.veryl
 * @brief Shared constants (UTMI encodings, PIDs) and CRC helpers for the
 *        USB 2.0 PHY / ULPI / device cores.
 *
 * UTMI encodings follow the UTMI 1.05 spec (and the Gowin USB 2.0
 * SoftPHY IP port definitions, IPUG781 table 4-1). PID values are the
 * 4-bit PID field (USB 2.0 spec table 8-1); on the wire the byte is
 * {~pid, pid}.
 *
 * CRC helpers implement the USB CRCs (USB 2.0 §8.3.5) as LSB-first
 * (reflected) shift registers, which is the natural form for a bit
 * stream that is transmitted LSB first:
 *   CRC5 : poly x^5+x^2+1 -> reflected 0x14, init 0x1F, residual 0x06
 *   CRC16: poly x^16+x^15+x^2+1 -> reflected 0xA001, init 0xFFFF,
 *          residual 0xB001
 * The value transmitted is the bitwise complement of the register, LSB
 * first (CRC16: low byte first). Feeding the received CRC field through
 * the same register leaves the residual constants above.
 */
package usb_pkg;
    // UTMI XcvrSelect
    localparam logic [2-1:0] XCVR_HS = 2'b00;
    localparam logic [2-1:0] XCVR_FS = 2'b01;
    localparam logic [2-1:0] XCVR_LS = 2'b10;

    // UTMI OpMode
    localparam logic [2-1:0] OPMODE_NORMAL      = 2'b00; // bit stuffing + NRZI
    localparam logic [2-1:0] OPMODE_NON_DRIVING = 2'b01; // TX high impedance
    localparam logic [2-1:0] OPMODE_RAW         = 2'b10; // no bit stuffing / NRZI (chirp)

    // UTMI LineState = {D-, D+}
    localparam logic [2-1:0] LINE_SE0 = 2'b00;
    localparam logic [2-1:0] LINE_J   = 2'b01; // FS polarity (D+ high)
    localparam logic [2-1:0] LINE_K   = 2'b10;
    localparam logic [2-1:0] LINE_SE1 = 2'b11;

    // Packet IDs (4-bit field, USB 2.0 table 8-1)
    localparam logic [4-1:0] PID_OUT   = 4'b0001;
    localparam logic [4-1:0] PID_IN    = 4'b1001;
    localparam logic [4-1:0] PID_SOF   = 4'b0101;
    localparam logic [4-1:0] PID_SETUP = 4'b1101;
    localparam logic [4-1:0] PID_DATA0 = 4'b0011;
    localparam logic [4-1:0] PID_DATA1 = 4'b1011;
    localparam logic [4-1:0] PID_DATA2 = 4'b0111;
    localparam logic [4-1:0] PID_MDATA = 4'b1111;
    localparam logic [4-1:0] PID_ACK   = 4'b0010;
    localparam logic [4-1:0] PID_NAK   = 4'b1010;
    localparam logic [4-1:0] PID_STALL = 4'b1110;
    localparam logic [4-1:0] PID_NYET  = 4'b0110;
    localparam logic [4-1:0] PID_PRE   = 4'b1100;
    localparam logic [4-1:0] PID_SPLIT = 4'b1000;
    localparam logic [4-1:0] PID_PING  = 4'b0100;

    localparam logic [5-1:0]  CRC5_INIT      = 5'h1F;
    localparam logic [5-1:0]  CRC5_RESIDUAL  = 5'h06;
    localparam logic [16-1:0] CRC16_INIT     = 16'hFFFF;
    localparam logic [16-1:0] CRC16_RESIDUAL = 16'hB001;

    function automatic logic [8-1:0] pid_byte(
        input var logic [4-1:0] pid
    ) ;
        return {~pid, pid};
    endfunction

    function automatic logic [5-1:0] crc5_bit(
        input var logic [5-1:0] crc,
        input var logic         b  
    ) ;
        logic         fb;
        logic [5-1:0] sh;
        fb = crc[0] ^ b;
        sh = {1'b0, crc[4:1]};
        return ((fb) ? ( sh ^ 5'h14 ) : ( sh ));
    endfunction

    function automatic logic [16-1:0] crc16_bit(
        input var logic [16-1:0] crc,
        input var logic          b  
    ) ;
        logic          fb;
        logic [16-1:0] sh;
        fb = crc[0] ^ b;
        sh = {1'b0, crc[15:1]};
        return ((fb) ? ( sh ^ 16'hA001 ) : ( sh ));
    endfunction

    // Update CRC16 with one byte (bit 0 first).
    function automatic logic [16-1:0] crc16_byte(
        input var logic [16-1:0] crc,
        input var logic [8-1:0]  d  
    ) ;
        logic [16-1:0] c;
        c = crc;
        for (int i = 0; i < 8; i++) begin
            c = crc16_bit(c, d[i]);
        end
        return c;
    endfunction

    // CRC5 over the 11-bit token field {endp, addr} (addr in bits 6:0).
    function automatic logic [5-1:0] crc5_token(
        input var logic [11-1:0] tok
    ) ;
        logic [5-1:0] c;
        c = CRC5_INIT;
        for (int i = 0; i < 11; i++) begin
            c = crc5_bit(c, tok[i]);
        end
        return c;
    endfunction
endpackage
//# sourceMappingURL=usb_pkg.sv.map
