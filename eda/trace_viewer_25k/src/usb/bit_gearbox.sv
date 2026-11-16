// SPDX-License-Identifier: BSL-1.0
// Copyright Kenta Ida 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          https://www.boost.org/LICENSE_1_0.txt)
/**
 * @file bit_gearbox.veryl
 * @brief Variable-count bit input (0..IN_MAX bits per clock, bit 0
 *        earliest) -> fixed OUT_W-bit words with a valid strobe.
 *
 * OUT_W must be >= IN_MAX so at most one word is emitted per clock.
 * o_word[0] is the earliest bit (matches the EasyCDR raw dout_o order
 * verified with the BERT).
 */
module BitGearbox #(
    parameter int unsigned IN_MAX = 9 ,
    parameter int unsigned OUT_W  = 16
) (
    input var logic i_clk,
    input var logic i_rst,

    input var logic [IN_MAX-1:0] i_bits ,
    input var logic [4-1:0]      i_nbits,

    output var logic             o_valid,
    output var logic [OUT_W-1:0] o_word 
);
    localparam int unsigned ACCW = OUT_W + IN_MAX;
    localparam int unsigned CNTW = $clog2(ACCW + 1);

    logic [ACCW-1:0] acc  ;
    logic [CNTW-1:0] count;

    logic [ACCW-1:0] acc_in  ;
    logic [CNTW-1:0] count_in;
    always_comb begin
        acc_in   = acc | ((ACCW'(i_bits)) << count);
        count_in = count + i_nbits;
    end

    always_ff @ (posedge i_clk) begin
        if (i_rst) begin
            acc     <= 0;
            count   <= 0;
            o_valid <= 1'b0;
            o_word  <= 0;
        end else begin
            o_valid <= 1'b0;
            if (count_in >= CNTW'(OUT_W)) begin
                o_valid <= 1'b1;
                o_word  <= acc_in[OUT_W - 1:0];
                acc     <= acc_in >> OUT_W;
                count   <= count_in - CNTW'(OUT_W);
            end else begin
                acc   <= acc_in;
                count <= count_in;
            end
        end
    end
endmodule
//# sourceMappingURL=bit_gearbox.sv.map
