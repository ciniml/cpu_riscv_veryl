// Testbench "host" on the far end of the RMII link, for running the Linux
// network driver in Verilator (sim/linux/tb_linux.sv):
//   - receives the DUT's frames (dibits, preamble/SFD, FCS check) and prints
//     a one-line summary of each;
//   - answers ARP requests for HOST_IP and ICMP echo requests to HOST_IP,
//     so `ping <host>` from the DUT completes end to end;
//   - mdio_phy_model: a minimal clause-22 PHY on the MDIO pins (ID
//     0x001CC816 = RTL8201F, link up, 100 Mb/s full duplex) so phylib binds
//     the same driver as on the board.
// The same CRC-32 conventions as src/eth_mac.veryl (reflected 0xEDB88320).
/* verilator lint_off WIDTHEXPAND */
/* verilator lint_off WIDTHTRUNC */
/* verilator lint_off INITIALDLY */
/* verilator lint_off BLKSEQ */
module rmii_host_model #(
    parameter logic [47:0] HOST_MAC = 48'h02_48_4F_53_54_00,   // "HOST"
    parameter logic [31:0] HOST_IP  = 32'h0A00_0001,           // 10.0.0.1
    parameter bit          VERBOSE  = 1
) (
    input  logic       pclk,
    input  logic [1:0] txd,      // from the DUT
    input  logic       txen,
    output logic [1:0] rxd,      // to the DUT
    output logic       crs_dv
);
    function automatic [31:0] crc32_update(input [31:0] crc, input [7:0] b);
        crc32_update = crc ^ b;
        for (int i = 0; i < 8; i++) crc32_update = (crc32_update >> 1) ^ (crc32_update[0] ? 32'hEDB88320 : 32'h0);
    endfunction

    // ---------------- receive from the DUT ----------------
    byte unsigned rxb [0:1600];
    int   rx_len;
    logic [7:0] rx_byte;
    int   rx_dib;
    logic rx_active;      // inside a frame (after SFD)
    logic in_pre;         // saw preamble, waiting for SFD
    logic txen_d;
    logic [31:0] rx_crc;
    int   rx_frames = 0, rx_bad = 0;

    // reply staging
    byte unsigned txb [0:1600];
    int   tx_len = 0;
    logic tx_req = 0;

    function automatic [15:0] csum16(input int start, input int len);
        longint s = 0;
        for (int i = 0; i < len; i += 2) begin
            s += (txb[start + i] << 8);
            if (i + 1 < len) s += txb[start + i + 1];
        end
        while (s >> 16) s = (s & 16'hFFFF) + (s >> 16);
        csum16 = ~s[15:0];
    endfunction

    task automatic handle_frame();
        logic [15:0] et;
        et = {rxb[12], rxb[13]};
        if (VERBOSE) $display("[eth-host] rx %0d B from %02x:%02x:%02x:%02x:%02x:%02x type %04x", rx_len,
                              rxb[6], rxb[7], rxb[8], rxb[9], rxb[10], rxb[11], et);
        if (tx_req) begin $display("[eth-host] busy, frame dropped"); return; end
        if (et == 16'h0806 && rx_len >= 42 && {rxb[20], rxb[21]} == 16'h0001
                && {rxb[38], rxb[39], rxb[40], rxb[41]} == HOST_IP) begin
            // ARP request for us -> reply
            for (int i = 0; i < 6; i++) begin txb[i] = rxb[6 + i]; txb[6 + i] = HOST_MAC[8*(5-i) +: 8]; end
            txb[12] = 8'h08; txb[13] = 8'h06;
            for (int i = 14; i < 20; i++) txb[i] = rxb[i];      // htype/ptype/hlen/plen
            txb[20] = 8'h00; txb[21] = 8'h02;                   // reply
            for (int i = 0; i < 6; i++) txb[22 + i] = HOST_MAC[8*(5-i) +: 8];
            for (int i = 0; i < 4; i++) txb[28 + i] = HOST_IP[8*(3-i) +: 8];
            for (int i = 0; i < 10; i++) txb[32 + i] = rxb[22 + i]; // target = sender
            for (int i = 42; i < 60; i++) txb[i] = 8'h00;           // pad to the minimum frame
            tx_len = 60; tx_req = 1;
            $display("[eth-host] ARP reply -> %0d.%0d.%0d.%0d", rxb[28], rxb[29], rxb[30], rxb[31]);
        end else if (et == 16'h0800 && rx_len >= 34 && rxb[23] == 8'd1
                && {rxb[30], rxb[31], rxb[32], rxb[33]} == HOST_IP) begin
            int ihl = (rxb[14] & 4'hF) * 4;
            int iplen = {rxb[16], rxb[17]};
            if (rxb[14 + ihl] == 8'd8) begin
                // ICMP echo request -> reply: swap MACs/IPs, type 0, new checksums
                for (int i = 0; i < 60; i++) txb[i] = 8'h00;
                for (int i = 0; i < rx_len; i++) txb[i] = rxb[i];
                for (int i = 0; i < 6; i++) begin txb[i] = rxb[6 + i]; txb[6 + i] = HOST_MAC[8*(5-i) +: 8]; end
                for (int i = 0; i < 4; i++) begin txb[26 + i] = rxb[30 + i]; txb[30 + i] = rxb[26 + i]; end
                txb[24] = 0; txb[25] = 0;
                {txb[24], txb[25]} = csum16(14, ihl);
                txb[14 + ihl] = 8'd0;
                txb[14 + ihl + 2] = 0; txb[14 + ihl + 3] = 0;
                {txb[14 + ihl + 2], txb[14 + ihl + 3]} = csum16(14 + ihl, iplen - ihl);
                tx_len = 14 + iplen; if (tx_len < 60) tx_len = 60; tx_req = 1;
                $display("[eth-host] ICMP echo reply seq %0d (%0d B)", {rxb[14 + ihl + 6], rxb[14 + ihl + 7]}, iplen - ihl);
            end
        end
    endtask

    initial begin
        rx_len = 0; rx_dib = 0; rx_active = 0; in_pre = 0; txen_d = 0; rx_crc = 32'hFFFFFFFF; rx_byte = 0;
    end
    always @(posedge pclk) begin
        txen_d <= txen;
        if (txen) begin
            if (!rx_active) begin
                if (txd == 2'b01) in_pre <= 1;
                else if (txd == 2'b11 && in_pre) begin rx_active <= 1; rx_dib <= 0; rx_len = 0; rx_crc <= 32'hFFFFFFFF; end
                else in_pre <= 0;
            end else begin
                rx_byte <= {txd, rx_byte[7:2]};
                rx_dib <= rx_dib + 1;
                if (rx_dib == 3) begin
                    rx_dib <= 0;
                    if (rx_len < 1600) rxb[rx_len] = {txd, rx_byte[7:2]};
                    rx_crc <= crc32_update(rx_crc, {txd, rx_byte[7:2]});
                    rx_len = rx_len + 1;
                end
            end
        end else if (txen_d) begin
            // end of frame
            if (rx_active) begin
                rx_frames++;
                if (rx_crc != 32'hDEBB20E3 || rx_len < 64) begin
                    rx_bad++;
                    $display("[eth-host] BAD frame: len %0d crc %08x", rx_len, rx_crc);
                end else begin
                    rx_len -= 4;      // strip FCS
                    handle_frame();
                end
            end
            rx_active <= 0; in_pre <= 0;
        end
    end

    // ---------------- transmit to the DUT ----------------
    typedef enum int {T_IDLE, T_PRE, T_DATA, T_FCS, T_IFG} tstate_t;
    tstate_t ts = T_IDLE;
    int   t_cnt, t_dib;
    logic [31:0] t_crc, t_fcs;
    logic [7:0]  t_byte;
    initial begin rxd = 2'b00; crs_dv = 1'b0; end
    always @(posedge pclk) begin
        case (ts)
            T_IDLE: begin
                rxd <= 2'b00; crs_dv <= 1'b0;
                if (tx_req) begin ts <= T_PRE; t_cnt <= 0; t_crc <= 32'hFFFFFFFF; end
            end
            T_PRE: begin
                crs_dv <= 1'b1;
                rxd <= (t_cnt == 31) ? 2'b11 : 2'b01;
                t_cnt <= t_cnt + 1;
                if (t_cnt == 31) begin ts <= T_DATA; t_cnt <= 0; t_dib <= 0; t_byte <= txb[0]; end
            end
            T_DATA: begin
                rxd <= t_byte[2*t_dib +: 2];
                if (t_dib == 3) begin
                    t_dib <= 0;
                    t_crc <= crc32_update(t_crc, t_byte);
                    if (t_cnt + 1 == tx_len) begin
                        ts <= T_FCS; t_fcs <= ~crc32_update(t_crc, t_byte); t_cnt <= 0;
                    end else begin
                        t_cnt <= t_cnt + 1; t_byte <= txb[t_cnt + 1];
                    end
                end else t_dib <= t_dib + 1;
            end
            T_FCS: begin
                rxd <= t_fcs[1:0]; t_fcs <= t_fcs >> 2;
                t_cnt <= t_cnt + 1;
                if (t_cnt == 15) begin ts <= T_IFG; t_cnt <= 0; end
            end
            T_IFG: begin
                rxd <= 2'b00; crs_dv <= 1'b0;
                t_cnt <= t_cnt + 1;
                if (t_cnt == 47) begin ts <= T_IDLE; tx_req = 0; end
            end
        endcase
    end
endmodule

// Minimal clause-22 PHY on a bit-banged MDIO bus. Registers are RW storage
// except the status/ID ones. The PHY drives MDIO after the rising MDC edge of
// the first turnaround bit (0) and then the 16 data bits, MSB first.
module mdio_phy_model #(
    parameter int PHY_ADDR = 0
) (
    input  logic mdc,
    input  logic mdio_out,   // DUT output
    input  logic mdio_oe,    // DUT drives the line
    output logic mdio_in     // what the DUT samples
);
    logic [15:0] regs [0:31];
    logic        drive = 0;
    logic        dval  = 1;
    int          st = 0;      // 0 idle/preamble, 1 ST0 seen... see below
    int          nbit;
    logic [1:0]  op;
    logic [4:0]  phy, reg_a;
    logic [15:0] wdata, rdata;
    int          ones = 0;
    int          reads = 0, writes = 0;

    assign mdio_in = mdio_oe ? mdio_out : (drive ? dval : 1'b1);

    initial begin
        for (int i = 0; i < 32; i++) regs[i] = 16'h0000;
        regs[0] = 16'h3100;   // AN enable, 100 Mb/s, full duplex
        regs[1] = 16'h786D;   // 100FD/HD 10FD/HD, AN complete, AN able, link up, ext regs
        regs[2] = 16'h001C;   // RTL8201F
        regs[3] = 16'hC816;
        regs[4] = 16'h01E1;   // ANAR: 10/100 HD/FD, 802.3
        regs[5] = 16'hC5E1;   // ANLPAR: partner all + ack
        regs[6] = 16'h0001;
    end

    // states: 0 preamble (count ones), 1 got ST=0 wait ST=1, 2 OP, 3 PHYAD, 4 REGAD, 5 TA1, 6 TA2/ data
    always @(posedge mdc) begin
        case (st)
            0: begin
                if (mdio_out) ones <= ones + 1;
                else if (ones >= 1) begin st <= 1; ones <= 0; end
                else ones <= 0;
                drive <= 0;
            end
            1: begin st <= mdio_out ? 2 : 0; nbit <= 0; end
            2: begin op <= {op[0], mdio_out}; nbit <= nbit + 1; if (nbit == 1) begin st <= 3; nbit <= 0; end end
            3: begin phy <= {phy[3:0], mdio_out}; nbit <= nbit + 1; if (nbit == 4) begin st <= 4; nbit <= 0; end end
            4: begin
                reg_a <= {reg_a[3:0], mdio_out}; nbit <= nbit + 1;
                if (nbit == 4) begin st <= 5; nbit <= 0; end
            end
            5: begin
                // rising edge of the first TA bit: for a read of our address, drive 0 now
                if (op == 2'b10 && phy == PHY_ADDR) begin
                    drive <= 1; dval <= 0; rdata <= regs[reg_a]; st <= 6; nbit <= 0;
                end else if (op == 2'b01) begin
                    st <= 7; nbit <= 0;
                end else st <= 0;
            end
            6: begin
                // read: after each edge present the next bit, MSB first
                // (bit 0 stays driven for one extra edge: the STA may sample after the
                // falling edge that follows the 16th data edge)
                if (nbit < 16) begin dval <= rdata[15 - nbit]; nbit <= nbit + 1; end
                else if (nbit == 16) nbit <= 17;
                else begin drive <= 0; st <= 0; ones <= 0; reads++; end
            end
            7: begin
                // write: second TA bit, then 16 data bits captured at the rising edge
                if (nbit == 0) nbit <= 1;
                else if (nbit <= 16) begin
                    wdata <= {wdata[14:0], mdio_out}; nbit <= nbit + 1;
                    if (nbit == 16) begin
                        if (phy == PHY_ADDR) begin
                            logic [15:0] v = {wdata[14:0], mdio_out};
                            if (reg_a == 0) v = v & ~16'h8200;  // reset / restart-AN self-clear
                            if (reg_a != 1 && reg_a != 2 && reg_a != 3 && reg_a != 5) regs[reg_a] = v;
                            writes++;
                        end
                        st <= 0; ones <= 0;
                    end
                end
            end
            default: st <= 0;
        endcase
    end
endmodule
