// Trace viewer simulation: TopViewer (src/top_viewer.veryl) with the
// firmware in its memory, an RVT word stream (data/*.mem, {err, K, byte}
// per line, replayed in a loop) on the receive input, and the video output
// written as PPM frames.
//   +rvt=<file>    stimulus (default data/linux_rvt.mem)
//   +ppm=<prefix>  write frames <prefix>NN.ppm (default frame_)
//   +frames=<n>    stop after n frames (default 4)
`timescale 1ns/1ps
module tb_viewer;
    logic clk = 0, pclk = 0, rclk = 0;
    always #10    clk  = ~clk;    // 50 MHz CPU
    always #6.734 pclk = ~pclk;   // 74.25 MHz pixel
    always #5.393 rclk = ~rclk;   // 92.71 MHz receive word clock (EasyCDR, words valid 4 of 5)
    logic rst = 1, prst = 1, rrst = 1;

    logic [31:0] gpio_out, dbg_pc;
    logic        uart_tx;
    logic [23:0] vd;
    logic        de, hs, vs;
    logic        rx_valid = 0, rx_err = 0;
    logic [8:0]  rx_word = 0;
    logic        uclk = 0, utx_valid, urx_valid = 0;
    logic [7:0]  utx_data, urx_data = 0;
    always #8.333 uclk = ~uclk;   // 60 MHz USB

    riscv_core_TopViewer #(
        .INIT_FILE_LANE0("../../eda/trace_viewer_25k/sw/viewer_0.hex"),
        .INIT_FILE_LANE1("../../eda/trace_viewer_25k/sw/viewer_1.hex"),
        .INIT_FILE_LANE2("../../eda/trace_viewer_25k/sw/viewer_2.hex"),
        .INIT_FILE_LANE3("../../eda/trace_viewer_25k/sw/viewer_3.hex"),
        .FONT_PATH("../../eda/trace_viewer_25k/src/font8x16.hex"),
        .CLOCK_FREQ_HZ(32'd400000)            // firmware "0.5 s" = 200k CPU cycles
    ) dut (
        .i_clk(clk), .i_rst(rst),
        .o_gpio_out(gpio_out), .i_gpio_in(32'd0), .i_uart_rx(1'b1), .o_uart_tx(uart_tx), .o_debug_pc(dbg_pc),
        .i_pix_clk(pclk), .i_pix_rst(prst),
        .o_video_data(vd), .o_video_de(de), .o_video_hsync(hs), .o_video_vsync(vs),
        .i_rx_clk(rclk), .i_rx_rst(rrst), .i_rx_valid(rx_valid), .i_rx_word(rx_word), .i_rx_err(rx_err),
        .i_rx_align(1'b1),
        .i_usb_clk(uclk), .i_usb_rst(rrst), .i_usb_configured(1'b1),
        .o_usb_tx_valid(utx_valid), .o_usb_tx_data(utx_data), .i_usb_tx_ready(1'b1),
        .i_usb_rx_valid(urx_valid), .i_usb_rx_data(urx_data), .o_usb_rx_ready());

    // ---- USB host model: 'H' (window 0x12345678: no hits) + 'V', later 'V' again (hot bins must be 0) ----
    logic [31:0] uw [1489];
    int          ub = 0, nrep = 0;
    always @(posedge uclk) if (utx_valid) begin
        uw[ub / 4][8 * (ub % 4) +: 8] = utx_data;
        ub = ub + 1;
        if (ub == 4 && uw[0][7:0] == 8'h68) begin $display("[tb_viewer] 'h' reply"); ub = 0; end
        if (ub == 1489 * 4) begin
            longint hs = 0; int hmax = 0;
            for (int i = 0; i < 1024; i++) begin hs += uw[1 + 144 + i]; if (uw[1 + 144 + i] > hmax) hmax = uw[1 + 144 + i]; end
            nrep++;
            $display("[tb_viewer] USB 'V' reply %0d: header %08x magic %08x hot_base %08x hot sum %0d -> %s", nrep, uw[0], uw[1], uw[1 + 13], hs,
                     (uw[0] == (32'h76 | 1488 << 8) && uw[1] == 32'h31545652 && (nrep == 1 || (uw[1 + 13] == 32'h12345678 && hs == 0))) ? "PASS" : "FAIL");
            ub = 0;
        end
    end
    initial begin
        static byte cmdb[8] = '{8'h48, 8'h78, 8'h56, 8'h34, 8'h12, 8'd12, 8'd2, 8'h56};
        wait (gpio_out >= 2);
        for (int i = 0; i < 8; i++) begin
            @(posedge uclk) begin urx_valid <= 1; urx_data <= cmdb[i]; end
            @(posedge uclk) urx_valid <= 0;
        end
        wait (gpio_out >= 5);
        @(posedge uclk) begin urx_valid <= 1; urx_data <= 8'h56; end
        @(posedge uclk) urx_valid <= 0;
    end

    // ---- RVT stimulus ----
    logic [9:0] vec [262144];
    int nvec = 0;
    initial begin
        string f;
        int fd;
        if (!$value$plusargs("rvt=%s", f)) f = "data/linux_rvt.mem";
        fd = $fopen(f, "r");
        if (fd == 0) $fatal(1, "cannot open %s", f);
        while (!$feof(fd) && nvec < 262144) if ($fscanf(fd, "%h\n", vec[nvec]) == 1) nvec++;
        $fclose(fd);
        $display("[tb_viewer] %0d stimulus words from %s", nvec, f);
    end
    int vi = 0, ph = 0;
    always @(posedge rclk) begin
        ph <= (ph == 4) ? 0 : ph + 1;
        if (rrst || ph == 4) begin
            rx_valid <= 0;
        end else begin
            rx_valid <= 1;
            rx_word  <= vec[vi][8:0];
            rx_err   <= vec[vi][9];
            vi       <= (vi + 1 == nvec) ? 0 : vi + 1;
        end
    end

    // ---- frames ----
    string prefix;
    int frames, fno = 0, x = 0, y = 0, fd = 0;
    logic vs_q = 0;
    initial begin
        if (!$value$plusargs("ppm=%s", prefix)) prefix = "frame_";
        if (!$value$plusargs("frames=%d", frames)) frames = 4;
        repeat (5) @(posedge clk);
        rst = 0; prst = 0; rrst = 0;
    end
    always @(posedge pclk) begin
        vs_q <= vs;
        if (vs && !vs_q) begin                       // start of a frame
            if (fd) begin
                $fclose(fd);
                $display("[tb_viewer] frame %0d written (pc=%h gpio=%h)", fno - 1, dbg_pc, gpio_out);
                if (fno >= frames) begin $display("[tb_viewer] USB bytes received: %0d", ub); $finish; end
            end
            fd = $fopen($sformatf("%s%02d.ppm", prefix, fno), "w");
            $fwrite(fd, "P3\n1280 720\n255\n");
            fno++; x = 0; y = 0;
        end else if (de && fd) begin
            $fwrite(fd, "%0d %0d %0d\n", vd[23:16], vd[15:8], vd[7:0]);
        end
    end
endmodule
