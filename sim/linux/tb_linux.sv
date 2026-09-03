// Standalone Verilator harness for booting Linux (or any large image)
// on the synthesizable `Top` with a big RAM.
//
// Plusargs:
//   +image=<prefix>  lane hex files <prefix>_0..3.hex loaded at RAM+0
//   +dtb=<prefix>    lane hex files loaded at word offset +dtb_off
//   +dtb_off=<words> (default 0x00FE0000 = byte 0x03F8_0000)
//   +boot=<prefix>   reset stub lane hex files loaded at +boot_off
//   +boot_off=<words> (default 0x00FC0000 = byte 0x03F0_0000)
//   +max_cycles=<n>  stop after n cycles (default 2_000_000_000)
//   +quiet_cycles=<n> stop when no UART output for n cycles (default 0 = off)
//   +pc_sample=<n>   print PC / privilege / mip every n cycles
//   +input=<file>    bytes to type into the UART (serially, 8N1)
//   +input_at=<n>    start typing at cycle n (default 0); after that,
//                    one byte is sent whenever the line is idle and at
//                    least +input_gap cycles (default 20000) have passed
//
// RAM: 64 MiB at 0x8000_0000 (MEM_WORDS = 16M). Reset vector = the boot
// stub at 0x83F0_0000. UART bytes are captured at the TX FIFO push and
// written to stdout; the serial line itself runs with a tiny divider so
// software polling THRE is not slowed down by the baud rate.

module tb_linux;
    logic clk = 0;
    logic rst = 1;
    logic [31:0] gpio_out;
    logic [31:0] debug_pc;
    logic        uart_tx;
    logic        uart_rx = 1'b1;

    always #5 clk = ~clk;

    localparam int MEM_WORDS = 16 * 1024 * 1024;
    localparam int BAUD_DIV  = 8;

    riscv_core_Top #(
        .MEM_WORDS    (MEM_WORDS),
        .BASE_ADDR    (32'h8000_0000),
        .START_ADDR   (32'h83F0_0000),
        .UART_BAUD_DIV(BAUD_DIV),
        .CLOCK_FREQ_HZ(32'd27_000_000)
    ) dut (
        .i_clk           (clk),
        .i_rst           (rst),
        .o_gpio_out      (gpio_out),
        .o_success       (),
        .o_exit          (),
        .o_debug_pc      (debug_pc),
        .i_uart_rx       (uart_rx),
        .o_uart_tx       (uart_tx),
        .i_gpio_in       (32'b0),
        .o_text_char_we  (),
        .o_text_char_addr(),
        .o_text_char_data(),
        .o_hub75_row_a   (), .o_hub75_row_b(), .o_hub75_row_c(), .o_hub75_row_d(), .o_hub75_row_e(),
        .o_hub75_r0      (), .o_hub75_g0(), .o_hub75_b0(),
        .o_hub75_r1      (), .o_hub75_g1(), .o_hub75_b1(),
        .o_hub75_oe      (), .o_hub75_lat(), .o_hub75_clk()
    );

    string  image, dtb, boot;
    longint max_cycles, quiet_cycles, dtb_off, boot_off;
    longint cycles, last_uart_cycle;

    task automatic load_lanes(input string prefix, input longint off);
        $readmemh({prefix, "_0.hex"}, dut.mem.mem0, off);
        $readmemh({prefix, "_1.hex"}, dut.mem.mem1, off);
        $readmemh({prefix, "_2.hex"}, dut.mem.mem2, off);
        $readmemh({prefix, "_3.hex"}, dut.mem.mem3, off);
    endtask

    initial begin
        max_cycles   = 2_000_000_000;
        quiet_cycles = 0;
        dtb_off      = 64'h00FE_0000;
        boot_off     = 64'h00FC_0000;
        void'($value$plusargs("max_cycles=%d", max_cycles));
        void'($value$plusargs("quiet_cycles=%d", quiet_cycles));
        void'($value$plusargs("dtb_off=%h", dtb_off));
        void'($value$plusargs("boot_off=%h", boot_off));
        if ($value$plusargs("image=%s", image)) load_lanes(image, 0);
        if ($value$plusargs("dtb=%s", dtb))     load_lanes(dtb, dtb_off);
        if ($value$plusargs("boot=%s", boot))   load_lanes(boot, boot_off);
        $display("[tb_linux] image=%s dtb=%s@%h boot=%s@%h max_cycles=%0d",
                 image, dtb, dtb_off * 4 + 32'h8000_0000, boot, boot_off * 4 + 32'h8000_0000, max_cycles);
        cycles = 0;
        last_uart_cycle = 0;
        repeat (10) @(posedge clk);
        rst = 0;
    end

    // UART console: capture bytes as software pushes them into the TX FIFO.
    always @(posedge clk) begin
        if (!rst && dut.uart.do_tx_push) begin
            $write("%c", dut.uart.wbyte);
            $fflush();
            last_uart_cycle = cycles;
        end
    end

    // Optional coarse PC sampling (+pc_sample=<cycles>) for "where is it
    // spinning" diagnostics without a full trace.
    longint pc_sample;
    initial begin
        pc_sample = 0;
        void'($value$plusargs("pc_sample=%d", pc_sample));
    end
    always @(posedge clk) begin
        if (pc_sample != 0 && cycles != 0 && (cycles % pc_sample) == 0)
            $display("\n[tb_linux] cycle %0d pc=%h priv=%0d mip=%h mie=%h mstatus=%h", cycles, debug_pc,
                     dut.core.csr.priv, dut.core.csr.mip, dut.core.csr.mie, dut.core.csr.mstatus);
    end

    always @(posedge clk) begin
        cycles <= cycles + 1;
        if (cycles >= max_cycles) begin
            $display("\n[tb_linux] max_cycles reached (pc=%h)", debug_pc);
            $finish;
        end
        if (quiet_cycles != 0 && cycles - last_uart_cycle > quiet_cycles) begin
            $display("\n[tb_linux] no UART output for %0d cycles (pc=%h)", quiet_cycles, debug_pc);
            $finish;
        end
    end

    // Synchronous-exception trace (+trap_from=<cycle>): every trap except
    // ECALLs (SBI calls are constant traffic) and interrupts.
    longint trap_from;
    initial begin
        trap_from = -1;
        void'($value$plusargs("trap_from=%d", trap_from));
    end
    always @(posedge clk) begin
        if (trap_from >= 0 && cycles >= trap_from && !rst && dut.core.mem_exc
                && !dut.core.mem_exc_cause[31]
                && dut.core.mem_exc_cause[3:0] != 4'd8 && dut.core.mem_exc_cause[3:0] != 4'd9
                && dut.core.mem_exc_cause[3:0] != 4'd11)
            $display("\n[trap] cycle %0d pc=%h cause=%0d tval=%h inst=%h priv=%0d", cycles,
                     dut.core.mem_reg_pc, dut.core.mem_exc_cause, dut.core.mem_exc_tval,
                     dut.core.mem_reg_inst, dut.core.csr.priv);
    end

    // UART input: bit-bang bytes from +input onto the RX line.
    string  input_file;
    longint input_at, input_gap;
    byte    input_bytes[$];
    initial begin
        int fd, c;
        input_at  = 0;
        input_gap = 20000;
        void'($value$plusargs("input_at=%d", input_at));
        void'($value$plusargs("input_gap=%d", input_gap));
        if ($value$plusargs("input=%s", input_file)) begin
            fd = $fopen(input_file, "r");
            if (fd != 0) begin
                c = $fgetc(fd);
                while (c != -1) begin
                    input_bytes.push_back(c[7:0]);
                    c = $fgetc(fd);
                end
                $fclose(fd);
            end
            $display("[tb_linux] input: %0d bytes from %s starting at cycle %0d", input_bytes.size(), input_file, input_at);
        end
    end

    task automatic send_byte(input byte b);
        int i;
        uart_rx = 1'b0;                          // start
        repeat (BAUD_DIV) @(posedge clk);
        for (i = 0; i < 8; i++) begin
            uart_rx = b[i];
            repeat (BAUD_DIV) @(posedge clk);
        end
        uart_rx = 1'b1;                          // stop
        repeat (BAUD_DIV) @(posedge clk);
    endtask

    initial begin
        longint next_send;
        wait (!rst);
        next_send = input_at;
        while (1) begin
            @(posedge clk);
            if (input_bytes.size() != 0 && cycles >= next_send) begin
                send_byte(input_bytes.pop_front());
                next_send = cycles + input_gap;
            end
        end
    end

    final begin
        $display("[tb_linux] cycles=%0d instret=%0d", cycles, dut.core.csr.minstret);
    end
endmodule
