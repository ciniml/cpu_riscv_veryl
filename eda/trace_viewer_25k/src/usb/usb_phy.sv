// SPDX-License-Identifier: BSL-1.0
// Copyright Kenta Ida 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          https://www.boost.org/LICENSE_1_0.txt)
/**
 * @file usb_phy.veryl
 * @brief USB 2.0 peripheral PHY with a UTMI (UTMI 1.05, 8-bit / 60 MHz)
 *        link interface, modelled after the Gowin USB 2.0 SoftPHY IP
 *        (IPUG781). Supports HS (480 Mbps), FS (12 Mbps) and LS
 *        (1.5 Mbps) peripheral operation.
 *
 * Serial side: the PHY is SerDes-agnostic. It consumes / produces 8 line
 * samples per 60 MHz clock (480 Msps, bit 0 first), which map directly
 * onto Gowin IDES8 / OSER8 primitives (see gowin/usb_phy_gowin.v). The
 * receiver set follows Gowin TN710: a differential D+/D- receiver for HS
 * data plus two single-ended comparators for LineState / FS / SE0. For
 * FS/LS-only designs use plain I/O: sample 0 only, i_rx_dd = i_rx_dp,
 * and replicate the TX bit. Termination controls follow the Gowin port
 * set: 1.5k pull-up enable and HS termination enables (pin driven low).
 *
 * Bus turnaround: o_rxactive falls at the start of the EOP; the
 * transmitter is held off until the minimum inter-packet gap of USB 2.0
 * §7.1.18 has elapsed (FS: 2 bit times after the SE0-SE0-J EOP, HS: 8
 * bit times), so a link may assert TxValid as soon as RxActive drops.
 */


module UsbPhy
    import usb_pkg::*;
#(
    parameter int unsigned W                 = 8 , // line samples per clock (8 at 60 MHz, 4 at 120 MHz)
    parameter int unsigned FS_CLOCKS_PER_BIT = 5 ,
    parameter int unsigned LS_CLOCKS_PER_BIT = 40,
    parameter bit          HS_EN             = 1  // 0: full / low speed only (the HS paths are constant-folded away)
) (
    input var logic i_clk, // 60 MHz
    input var logic i_rst,

    // ---- UTMI (link side) ----
    input  var logic [8-1:0] i_utmi_data_out  ,
    input  var logic         i_utmi_txvalid   ,
    output var logic         o_utmi_txready   ,
    output var logic [8-1:0] o_utmi_data_in   ,
    output var logic         o_utmi_rxactive  ,
    output var logic         o_utmi_rxvalid   ,
    output var logic         o_utmi_rxerror   ,
    output var logic [2-1:0] o_utmi_linestate ,
    input  var logic [2-1:0] i_utmi_opmode    ,
    input  var logic [2-1:0] i_utmi_xcvrselect,
    input  var logic         i_utmi_termselect,

    // ---- serial side (W samples / clock, [0] earliest) ----
    input  var logic [W-1:0] i_rx_dp      , // single-ended D+ comparator
    input  var logic [W-1:0] i_rx_dn      , // single-ended D- comparator
    input  var logic [W-1:0] i_rx_dd      , // differential D+/D- receiver (HS data); tie to i_rx_dp for FS-only
    input  var logic         i_rx_dd_valid, // 1 normally; an external HS CDR + gearbox drops it on clocks without W new bits
    output var logic [W-1:0] o_tx_dp      ,
    output var logic [W-1:0] o_tx_dn      ,
    output var logic         o_tx_oe      ,

    // ---- termination control ----
    output var logic o_pullup_dp_en, // 1.5k pull-up on D+ (FS / HS-capable device)
    output var logic o_pullup_dn_en, // 1.5k pull-up on D- (LS device)
    output var logic o_term_dp_en  , // 45 ohm HS termination on D+
    output var logic o_term_dn_en   // 45 ohm HS termination on D-
);
    logic rxactive;
    logic tx_oe   ;

    logic hs_mode; always_comb hs_mode = i_utmi_xcvrselect == XCVR_HS;
    logic ls_mode; always_comb ls_mode = i_utmi_xcvrselect == XCVR_LS;

    // Inter-packet guard, measured from RxActive falling (= first SE0 of
    // the FS EOP / HS EOP stuff error). FS: EOP(2 SE0 + 1 J) + 2 bit gap
    // = 25 bit-clocks -> 26; LS scaled x8; HS: 8 bit times = 1 clock. (The
    // HS front end's own pipeline already puts RxActive well past the EOP;
    // the device response must start within 192 bit times of it.)
    localparam int unsigned         GUARD_FS = FS_CLOCKS_PER_BIT * 5 + 1;
    localparam int unsigned         GUARD_LS = LS_CLOCKS_PER_BIT * 5 + 1;
    localparam int unsigned         GUARD_HS = 8 / W;
    logic        [9-1:0] gap_cnt ;
    logic        [9-1:0] guard   ; always_comb guard    = ((hs_mode) ? (
        9'(GUARD_HS)
    ) : (
        (((ls_mode) ? ( 9'(GUARD_LS) ) : ( 9'(GUARD_FS) )))
    ));

    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            gap_cnt <= 9'h1FF;
        end else if (rxactive) begin
            gap_cnt <= 0;
        end else if (gap_cnt != 9'h1FF) begin
            gap_cnt <= gap_cnt + 1;
        end
    end
    logic tx_allowed; always_comb tx_allowed = !rxactive && (gap_cnt >= guard);

    UsbPhyRx #(
        .W                 (W                ),
        .HS_EN             (HS_EN            ),
        .FS_CLOCKS_PER_BIT (FS_CLOCKS_PER_BIT),
        .LS_CLOCKS_PER_BIT (LS_CLOCKS_PER_BIT)
    ) u_rx (
        .i_clk       (i_clk            ),
        .i_rst       (i_rst            ),
        .i_dp        (i_rx_dp          ),
        .i_dn        (i_rx_dn          ),
        .i_dd        (i_rx_dd          ),
        .i_dd_valid  (i_rx_dd_valid    ),
        .i_xcvr      (i_utmi_xcvrselect),
        .i_termsel   (i_utmi_termselect),
        .i_tx_oe     (tx_oe            ),
        .o_linestate (o_utmi_linestate ),
        .o_rxactive  (rxactive         ),
        .o_rxvalid   (o_utmi_rxvalid   ),
        .o_rxerror   (o_utmi_rxerror   ),
        .o_data      (o_utmi_data_in   )
    );

    UsbPhyTx #(
        .SW                (W                ),
        .HS_EN             (HS_EN            ),
        .FS_CLOCKS_PER_BIT (FS_CLOCKS_PER_BIT),
        .LS_CLOCKS_PER_BIT (LS_CLOCKS_PER_BIT)
    ) u_tx (
        .i_clk        (i_clk            ),
        .i_rst        (i_rst            ),
        .i_txvalid    (i_utmi_txvalid   ),
        .i_data       (i_utmi_data_out  ),
        .o_txready    (o_utmi_txready   ),
        .i_xcvr       (i_utmi_xcvrselect),
        .i_opmode     (i_utmi_opmode    ),
        .i_tx_allowed (tx_allowed       ),
        .o_dp         (o_tx_dp          ),
        .o_dn         (o_tx_dn          ),
        .o_oe         (tx_oe            ),
        .o_tx_active  (                 )
    );

    always_comb o_utmi_rxactive = rxactive;
    always_comb o_tx_oe         = tx_oe;

    // TermSelect = 1: FS/LS pull-up (D+ for FS/HS-capable, D- for LS);
    // TermSelect = 0: HS 45 ohm terminations (UTMI 1.05 table 3-5).
    always_comb o_pullup_dp_en = i_utmi_termselect && !ls_mode;
    always_comb o_pullup_dn_en = i_utmi_termselect && ls_mode;
    always_comb o_term_dp_en   = !i_utmi_termselect;
    always_comb o_term_dn_en   = !i_utmi_termselect;
endmodule
//# sourceMappingURL=usb_phy.sv.map
