// Shared body of the EthMac tests (src/tb_eth.veryl): an EthMac with its
// RMII TX looped back into RX, a testbench RMII source for the error
// cases, a golden CRC-32, and a wire monitor. See doc/ethernet.md.
/* verilator lint_off WIDTHEXPAND */
/* verilator lint_off WIDTHTRUNC */
/* verilator lint_off INITIALDLY */
module eth_mac_tb #(parameter int BUS_HALF = 18, parameter string TAG = "eth");
    logic clk = 0;
    logic pclk = 0;
    logic rst = 1;
    always #(BUS_HALF) clk = ~clk;
    always #10 pclk = ~pclk;               // 50 MHz RMII

    riscv_core_BusIf bus ();
    logic [1:0] txd;
    logic       txen;
    logic [1:0] rxd, src_rxd;
    logic       crs_dv, src_dv;
    logic       use_src = 0;               // 1: testbench RMII source drives RX
    logic       use_host = 0;              // 1: rmii_host_model (ARP/ICMP responder) on the link
    logic [1:0] host_rxd; logic host_dv;
    rmii_host_model #(.VERBOSE(0)) host (.pclk(pclk), .txd(txd), .txen(txen), .rxd(host_rxd), .crs_dv(host_dv));
    assign rxd    = use_host ? host_rxd : use_src ? src_rxd : txd;
    assign crs_dv = use_host ? host_dv  : use_src ? src_dv  : txen;
    logic irq, mdc, mdio_out, mdio_oe, phy_rst_n;

    riscv_core_EthMac dut (
        .i_clk(clk), .i_rst(rst), .bus(bus), .o_interrupt(irq),
        .i_phy_clk(pclk), .o_txd(txd), .o_txen(txen), .i_rxd(rxd), .i_crs_dv(crs_dv),
        .o_mdc(mdc), .o_mdio_out(mdio_out), .o_mdio_oe(mdio_oe), .i_mdio_in(1'b1), .o_phy_rst_n(phy_rst_n)
    );

    localparam [31:0] TX_DATA = 32'h00, TX_CTRL = 32'h04, TX_STATUS = 32'h08, RX_STATUS = 32'h0C,
                      RX_DATA = 32'h10, RX_CTRL = 32'h14, MDIO = 32'h18, IRQ = 32'h1C,
                      MAC_LO = 32'h28, MAC_HI = 32'h2C;

    // ---- golden CRC-32 ----
    function automatic [31:0] crc32_update(input [31:0] crc, input [7:0] b);
        logic [31:0] c; c = crc ^ {24'b0, b};
        for (int i = 0; i < 8; i++) c = c[0] ? ((c >> 1) ^ 32'hEDB88320) : (c >> 1);
        return c;
    endfunction

    // ---- bus tasks ----
    // Back-to-back capable: the request is presented right after an edge and
    // handshakes at the next edge where ready is high (like a CPU store
    // stream), so consecutive writes can handshake on consecutive cycles.
    task automatic bus_write(input [31:0] addr, input [31:0] data, input [3:0] strb);
        bus.valid <= 1; bus.addr <= addr; bus.we <= 1; bus.wstrb <= strb; bus.wdata <= data;
        @(posedge clk);
        while (!bus.ready) @(posedge clk);
        bus.valid <= 0; bus.we <= 0;
    endtask
    task automatic bus_read(input [31:0] addr, output [31:0] data);
        @(posedge clk);
        bus.valid <= 1; bus.addr <= addr; bus.we <= 0; bus.wstrb <= 0;
        @(posedge clk);
        while (!bus.ready) @(posedge clk);
        bus.valid <= 0;
        while (!bus.rvalid) @(posedge clk);
        data = bus.rdata;
    endtask

    // ---- frame helpers ----
    byte unsigned frame [0:1600];
    byte unsigned rx    [0:1600];
    int errors = 0;
    int frames_sent_exp = 0;

    task automatic fill(input int len, input int seed);
        for (int i = 0; i < len; i++) frame[i] = (seed * 7 + i * 13 + (i >> 3)) & 8'hff;
    endtask

    // push `len` bytes of `frame` with random store widths / lane masks, then commit
    task automatic send_frame(input int len);
        int i; int k; logic [3:0] strb; logic [31:0] w; logic [31:0] st;
        bus_read(TX_STATUS, st);
        if (st[11:0] < len) begin $display("[%s] tx space %0d < %0d", TAG, st[11:0], len); errors++; end
        i = 0;
        while (i < len) begin
            k = $urandom_range(1, 4); if (k > len - i) k = len - i;
            // choose k distinct lanes in increasing order; bytes go to those lanes
            strb = 0; w = 0;
            case (k)
                4: strb = 4'b1111;
                3: strb = ($urandom % 2) ? 4'b0111 : 4'b1110;
                2: begin case ($urandom % 3) 0: strb = 4'b0011; 1: strb = 4'b0110; default: strb = 4'b1001; endcase end
                default: strb = 4'b0001 << ($urandom % 4);
            endcase
            for (int l = 0; l < 4; l++) if (strb[l]) begin w[8*l +: 8] = frame[i]; i++; end
            bus_write(TX_DATA, w, strb);
        end
        bus_write(TX_CTRL, len, 4'hF);
        frames_sent_exp++;
    endtask

    // wait for a frame, check it against `frame`/`len` (padded), release it
    task automatic recv_check(input int len, input bit expect_ok, input string what);
        logic [31:0] st, w; int exp_len; int n; int guard;
        exp_len = len < 60 ? 60 : len;
        guard = 0;
        do begin bus_read(RX_STATUS, st); guard++; if (guard > 200000) begin $display("[%s] %s: no frame", TAG, what); errors++; return; end end while (!st[15]);
        if (st[10:0] != exp_len) begin $display("[%s] %s: len %0d != %0d", TAG, what, st[10:0], exp_len); errors++; end
        if (st[16] != expect_ok) begin $display("[%s] %s: fcs_ok %0d != %0d", TAG, what, st[16], expect_ok); errors++; end
        n = 0;
        while (n < st[10:0]) begin
            bus_read(RX_DATA, w);
            for (int l = 0; l < 4 && n < st[10:0]; l++) begin
                rx[n] = w[8*l +: 8];
                if (n < len) begin
                    if (rx[n] != frame[n]) begin if (errors < 10) $display("[%s] %s: byte %0d = %02x != %02x", TAG, what, n, rx[n], frame[n]); errors++; end
                end else if (rx[n] != 0) begin $display("[%s] %s: pad byte %0d = %02x", TAG, what, n, rx[n]); errors++; end
                n++;
            end
        end
        bus_write(RX_CTRL, 1, 4'hF);
    endtask

    // ---- testbench RMII source ----
    task automatic src_dibit(input [1:0] d, input bit dv);
        @(posedge pclk); src_rxd <= d; src_dv <= dv;
    endtask
    // send bytes[0..len) with preamble/SFD; fcs: computed unless corrupt; toggle_end: CRS_DV
    // toggles (0 on first dibit, 1 on second) for the last `toggle_nibbles` nibbles
    task automatic src_frame(input int len, input bit corrupt, input int toggle_nibbles);
        logic [31:0] crc; logic [31:0] fcs; int total; byte unsigned b; int dib; bit dv;
        for (int i = 0; i < 7; i++) for (int j = 0; j < 4; j++) src_dibit(2'b01, 1);
        src_dibit(2'b01, 1); src_dibit(2'b01, 1); src_dibit(2'b01, 1); src_dibit(2'b11, 1);
        crc = 32'hFFFFFFFF;
        for (int i = 0; i < len; i++) crc = crc32_update(crc, frame[i]);
        fcs = ~crc; if (corrupt) fcs = fcs ^ 32'h00010000;
        total = len + 4; dib = 0;
        for (int i = 0; i < total; i++) begin
            b = i < len ? frame[i] : fcs[8*(i-len) +: 8];
            for (int j = 0; j < 4; j++) begin
                // dibit index within frame = dib; nibble index = dib/2; toggle on the last nibbles
                dv = 1;
                if ((total * 2 - dib / 2) <= toggle_nibbles) dv = (dib % 2 == 1);
                src_dibit(b[2*j +: 2], dv);
                dib++;
            end
        end
        src_dibit(2'b00, 0); src_dibit(2'b00, 0);
        for (int i = 0; i < 48; i++) src_dibit(2'b00, 0);
    endtask

    // ---- wire monitor: recompute the FCS the DUT put on the wire ----
    logic [31:0] mon_crc; int mon_bytes; logic [7:0] mon_byte; int mon_dib; bit mon_in; int mon_frames_ok = 0; int mon_frames_bad = 0;
    logic txen_d;
    always @(posedge pclk) begin
        txen_d <= txen;
        if (txen && !txen_d) begin mon_in = 0; mon_dib = 0; mon_bytes = 0; mon_crc = 32'hFFFFFFFF; end
        if (txen) begin
            if (!mon_in) begin if (txd == 2'b11) mon_in = 1; end
            else begin
                mon_byte = {txd, mon_byte[7:2]}; mon_dib++;
                if (mon_dib == 4) begin mon_dib = 0; mon_crc = crc32_update(mon_crc, mon_byte); mon_bytes++; end
            end
        end
        if (!txen && txen_d && mon_in) begin
            if (mon_crc == 32'hDEBB20E3 && mon_bytes >= 64) mon_frames_ok++; else begin mon_frames_bad++; $display("[%s] wire: bad FCS/len (%0d bytes)", TAG, mon_bytes); end
        end
    end

    initial begin
        logic [31:0] st; int len; int rxerr_before;
        bus.valid = 0; bus.we = 0; bus.addr = 0; bus.wdata = 0; bus.wstrb = 0;
        src_rxd = 0; src_dv = 0;
        repeat (5) @(posedge clk); rst = 0; repeat (5) @(posedge clk);

        // 1. random frames through the loopback
        for (int t = 0; t < 40; t++) begin
            case (t) 0: len = 1; 1: len = 59; 2: len = 60; 3: len = 61; 4: len = 1500; 5: len = 1518; default: len = $urandom_range(1, 1518); endcase
            fill(len, t);
            send_frame(len);
            recv_check(len, 1, $sformatf("loop#%0d len=%0d", t, len));
        end
        // 2a. back-to-back: three frames queued before reading
        fill(100, 100); send_frame(100);
        fill(100, 100); recv_check(100, 1, "b2b#0");   // (re-fill: the buffer is shared)
        fill(200, 101); send_frame(200); fill(300, 102); send_frame(300);
        fill(200, 101); recv_check(200, 1, "b2b#1");
        fill(300, 102); recv_check(300, 1, "b2b#2");
        // 2b. abort: pushed bytes vanish, nothing is sent
        bus_read(TX_STATUS, st);
        bus_write(TX_DATA, 32'hdeadbeef, 4'hF); bus_write(TX_DATA, 32'h11223344, 4'hF);
        bus_write(TX_CTRL, 32'h8000_0000, 4'hF);
        fill(80, 103); send_frame(80); recv_check(80, 1, "after-abort");
        // 2c. release with unread bytes: read one word of a frame, release, next frame intact
        fill(120, 104); send_frame(120); fill(90, 105); send_frame(90);
        begin
            logic [31:0] w; int guard = 0;
            do begin bus_read(RX_STATUS, st); guard++; end while (!st[15] && guard < 100000);
            bus_read(RX_DATA, w); bus_write(RX_CTRL, 1, 4'hF);
        end
        fill(90, 105); recv_check(90, 1, "after-partial-release");
        // 3. testbench RMII source
        use_src = 1;
        bus_read(RX_STATUS, st); rxerr_before = st[31:24];
        fill(200, 200); src_frame(200, 0, 0);     recv_check(200, 1, "src-good");
        fill(200, 201); src_frame(200, 0, 3);     recv_check(200, 1, "src-toggle-end");
        fill(200, 202); src_frame(200, 1, 0);     recv_check(200, 0, "src-bad-fcs");
        fill(40, 203);  src_frame(40, 0, 0);      // runt (44 bytes on the wire): dropped
        fill(64, 204);  src_frame(64, 0, 0);      recv_check(64, 1, "src-after-runt");
        bus_read(RX_STATUS, st);
        if (st[31:24] != rxerr_before + 1) begin $display("[%s] rx error count %0d != %0d", TAG, st[31:24], rxerr_before + 1); errors++; end
        // overflow: 8 KiB FIFO; five 1518-byte frames (7590 B + row padding)
        // fit, a sixth 1000-byte frame does not -> dropped
        for (int f = 0; f < 5; f++) begin fill(1518, 205 + f); src_frame(1518, 0, 0); end
        fill(1000, 250); src_frame(1000, 0, 0);
        for (int f = 0; f < 5; f++) begin fill(1518, 205 + f); recv_check(1518, 1, "src-big"); end
        bus_read(RX_STATUS, st);
        if (st[15]) begin $display("[%s] overflowed frame was delivered", TAG); errors++; end
        if (st[31:24] != rxerr_before + 2) begin $display("[%s] rx error count after overflow %0d != %0d", TAG, st[31:24], rxerr_before + 2); errors++; end
        fill(500, 207); src_frame(500, 0, 0); recv_check(500, 1, "src-after-overflow");
        // 3b. destination address filter: station = 02:11:22:33:44:55
        bus_write(MAC_LO, 32'h33221102, 4'hF); bus_write(MAC_HI, 32'h00015544, 4'hF);
        bus_read(MAC_LO, st); if (st != 32'h33221102) begin $display("[%s] MAC_LO readback %08x", TAG, st); errors++; end
        bus_read(MAC_HI, st); if (st != 32'h00015544) begin $display("[%s] MAC_HI readback %08x", TAG, st); errors++; end
        bus_read(RX_STATUS, st); rxerr_before = st[31:24];
        fill(100, 300); frame[0]=8'h02; frame[1]=8'h11; frame[2]=8'h22; frame[3]=8'h33; frame[4]=8'h44; frame[5]=8'h55;
        src_frame(100, 0, 0); recv_check(100, 1, "filt-unicast-match");
        fill(100, 301); frame[0]=8'h02; frame[1]=8'h11; frame[2]=8'h22; frame[3]=8'h33; frame[4]=8'h44; frame[5]=8'h56;
        src_frame(100, 0, 0);                       // last byte differs: dropped silently
        fill(100, 302); frame[0]=8'h12; frame[1]=8'h11; frame[2]=8'h22; frame[3]=8'h33; frame[4]=8'h44; frame[5]=8'h55;
        src_frame(100, 0, 0);                       // first byte differs (unicast): dropped
        fill(100, 303); for (int i = 0; i < 6; i++) frame[i] = 8'hFF;
        src_frame(100, 0, 0); recv_check(100, 1, "filt-broadcast");
        fill(100, 304); frame[0]=8'h01; frame[1]=8'h00; frame[2]=8'h5E; frame[3]=8'h00; frame[4]=8'h00; frame[5]=8'h01;
        src_frame(100, 0, 0); recv_check(100, 1, "filt-multicast");
        fill(100, 305); frame[0]=8'h02; frame[1]=8'h11; frame[2]=8'h22; frame[3]=8'h33; frame[4]=8'h44; frame[5]=8'h55;
        src_frame(100, 1, 0); recv_check(100, 0, "filt-match-bad-fcs");
        bus_read(RX_STATUS, st);
        if (st[15]) begin $display("[%s] filtered frame was delivered", TAG); errors++; end
        if (st[31:24] != rxerr_before) begin $display("[%s] filter changed the error count %0d != %0d", TAG, st[31:24], rxerr_before); errors++; end
        bus_write(MAC_HI, 32'h00005544, 4'hF);      // filter off: foreign unicast accepted again
        fill(100, 306); frame[0]=8'h02; frame[1]=8'h11; frame[2]=8'h22; frame[3]=8'h33; frame[4]=8'h44; frame[5]=8'h56;
        src_frame(100, 0, 0); recv_check(100, 1, "filt-off");
        use_src = 0;
        // 3c. rmii_host_model (used by sim/linux): ARP request -> 60-byte ARP reply,
        //     ICMP echo request -> echo reply with valid IP/ICMP checksums
        use_host = 1;
        bus_write(MAC_HI, 32'h00005544, 4'hF);      // filter off (loopback frames below must still pass)
        begin
            int n;
            // ARP request: who has 10.0.0.1 tell 10.0.0.2 (02:11:22:33:44:55)
            for (int i = 0; i < 60; i++) frame[i] = 0;
            for (int i = 0; i < 6; i++) frame[i] = 8'hFF;
            frame[6]=8'h02; frame[7]=8'h11; frame[8]=8'h22; frame[9]=8'h33; frame[10]=8'h44; frame[11]=8'h55;
            frame[12]=8'h08; frame[13]=8'h06; frame[14]=0; frame[15]=1; frame[16]=8'h08; frame[17]=0; frame[18]=6; frame[19]=4;
            frame[20]=0; frame[21]=1;
            for (int i = 0; i < 6; i++) frame[22+i] = frame[6+i];
            frame[28]=10; frame[29]=0; frame[30]=0; frame[31]=2;
            frame[38]=10; frame[39]=0; frame[40]=0; frame[41]=1;
            send_frame(60);
            // expected reply
            for (int i = 0; i < 6; i++) begin frame[i] = frame[6+i]; end
            frame[6]=8'h02; frame[7]=8'h48; frame[8]=8'h4F; frame[9]=8'h53; frame[10]=8'h54; frame[11]=8'h00;
            frame[21]=2;
            for (int i = 0; i < 6; i++) frame[22+i] = frame[6+i];
            frame[28]=10; frame[29]=0; frame[30]=0; frame[31]=1;
            for (int i = 0; i < 6; i++) frame[32+i] = frame[i];
            frame[38]=10; frame[39]=0; frame[40]=0; frame[41]=2;
            recv_check(60, 1, "host-arp-reply");
            // ICMP echo request 10.0.0.2 -> 10.0.0.1, 32 data bytes
            for (int i = 0; i < 74; i++) frame[i] = 0;
            frame[0]=8'h02; frame[1]=8'h48; frame[2]=8'h4F; frame[3]=8'h53; frame[4]=8'h54; frame[5]=8'h00;
            frame[6]=8'h02; frame[7]=8'h11; frame[8]=8'h22; frame[9]=8'h33; frame[10]=8'h44; frame[11]=8'h55;
            frame[12]=8'h08; frame[13]=8'h00;
            frame[14]=8'h45; frame[16]=0; frame[17]=60; frame[18]=8'h12; frame[19]=8'h34; frame[22]=64; frame[23]=1;
            frame[26]=10; frame[27]=0; frame[28]=0; frame[29]=2; frame[30]=10; frame[31]=0; frame[32]=0; frame[33]=1;
            begin longint sum = 0; for (int i = 14; i < 34; i += 2) sum += {frame[i], frame[i+1]};
                  while (sum >> 16) sum = (sum & 16'hFFFF) + (sum >> 16); {frame[24], frame[25]} = ~sum[15:0]; end
            frame[34]=8; frame[35]=0; frame[38]=8'hAB; frame[39]=8'hCD; frame[40]=0; frame[41]=7;
            for (int i = 0; i < 32; i++) frame[42+i] = i;
            begin longint sum = 0; for (int i = 34; i < 74; i += 2) sum += {frame[i], frame[i+1]};
                  while (sum >> 16) sum = (sum & 16'hFFFF) + (sum >> 16); {frame[36], frame[37]} = ~sum[15:0]; end
            send_frame(74);
            // expected reply: MACs/IPs swapped, type 0, checksums recomputed
            for (int i = 0; i < 6; i++) begin frame[i] = frame[6+i]; end
            frame[6]=8'h02; frame[7]=8'h48; frame[8]=8'h4F; frame[9]=8'h53; frame[10]=8'h54; frame[11]=8'h00;
            frame[26]=10; frame[27]=0; frame[28]=0; frame[29]=1; frame[30]=10; frame[31]=0; frame[32]=0; frame[33]=2;
            frame[24]=0; frame[25]=0;
            begin longint sum = 0; for (int i = 14; i < 34; i += 2) sum += {frame[i], frame[i+1]};
                  while (sum >> 16) sum = (sum & 16'hFFFF) + (sum >> 16); {frame[24], frame[25]} = ~sum[15:0]; end
            frame[34]=0; frame[36]=0; frame[37]=0;
            begin longint sum = 0; for (int i = 34; i < 74; i += 2) sum += {frame[i], frame[i+1]};
                  while (sum >> 16) sum = (sum & 16'hFFFF) + (sum >> 16); {frame[36], frame[37]} = ~sum[15:0]; end
            recv_check(74, 1, "host-icmp-reply");
        end
        use_host = 0;
        // 4. counters / wire monitor / TX FIFO fully drained (no bytes left over
        //    from a commit that overtook the staging register)
        repeat (200) @(posedge clk);
        bus_read(TX_STATUS, st);
        if (st[11:0] != 12'd2048) begin $display("[%s] TX FIFO not empty after all frames: free=%0d (leftover bytes)", TAG, st[11:0]); errors++; end
        if (st[31:24] != (frames_sent_exp & 8'hff)) begin $display("[%s] frames_tx %0d != %0d", TAG, st[31:24], frames_sent_exp); errors++; end
        if (mon_frames_ok != frames_sent_exp || mon_frames_bad != 0) begin $display("[%s] wire monitor ok=%0d bad=%0d exp=%0d", TAG, mon_frames_ok, mon_frames_bad, frames_sent_exp); errors++; end
        if (errors == 0) $display("[%s] PASS (%0d frames)", TAG, frames_sent_exp);
        else $fatal(1, "[%s] FAIL: %0d errors", TAG, errors);
        $finish;
    end
    initial begin #200_000_000; $fatal(1, "[%s] TIMEOUT", TAG); end
endmodule
