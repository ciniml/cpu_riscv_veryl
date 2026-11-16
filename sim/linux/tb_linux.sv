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
//   +input_after=<s> start typing once the UART output contains <s>
//                    (checked at each output byte); overrides +input_at
//   +input_at=<n>    start typing at cycle n (default 0); after that,
//                    one byte is sent whenever the line is idle and at
//                    least +input_gap cycles (default 20000) have passed
//   +input_prompt=<s> after each newline sent, wait until <s> (e.g. "# ")
//                    has been output before sending the next line, so a
//                    script is not typed into a shell that is still
//                    starting (busybox login/ash flush pending input)
//
// RAM: 64 MiB at 0x8000_0000 (MEM_WORDS = 16M); with +define+DDR3 (make
// DDR3=1) the DUT is TopDdr3 with the 128 MiB DDR3 model instead. Reset vector = the boot
// stub at 0x83F0_0000. UART bytes are captured at the TX FIFO push and
// written to stdout; the serial line itself runs with a tiny divider so
// software polling THRE is not slowed down by the baud rate.

// Build-time knobs (verilator -G): -GENABLE_CACHE=0, -GMEM_DELAY=20,
// -GICACHE_BYTES=16384, -GDCACHE_BYTES=8192; the Primer 20K wrapper's TopDdr3
// configuration is -GICACHE_PREFETCH=0 -GDDR3_RECAL=1 (make DDR3=1 HWCFG=1)
module tb_linux #(
    parameter bit ENABLE_CACHE = 1,
    parameter int ICACHE_BYTES = 8192,
    parameter bit ICACHE_PREFETCH = 1,
    parameter int DCACHE_BYTES = 4096,
    parameter bit DDR3_RECAL   = 0,     // TopDdr3 periodic read re-calibration (on in the Primer 20K wrapper)
    parameter int MEM_DELAY    = 0
);
    logic clk = 0;
    logic rst = 1;
    logic [31:0] gpio_out;
    logic [31:0] debug_pc;
    logic        uart_tx;
    logic        uart_rx = 1'b1;

    // Clock half periods (time units) and the pclk start phase are
    // plusargs so the CPU : DDR3-pclk ratio / phase of a given FPGA build
    // can be reproduced: +clk_half=11 +mem_half=4 = 27 : 74.25 MHz (2.75,
    // Primer 20K), +clk_half=11 +mem_half=3 ~ 20.25 : 74.25 (CPU_SLOW).
    int clk_half = 5, mem_half = 2, mem_phase = 0, eth_half = 10;
    initial begin
        void'($value$plusargs("clk_half=%d", clk_half));
        forever #(clk_half) clk = ~clk;
    end

`ifdef DDR3
    localparam int MEM_WORDS = 32 * 1024 * 1024;   // 128 MiB DDR3
`else
    localparam int MEM_WORDS = 16 * 1024 * 1024;
`endif
    localparam int BAUD_DIV  = 8;

`ifdef DDR3
    // DDR3 configuration: TopDdr3 + the behavioural DRAM model. The
    // 8 KiB bootrom BSRAM at 0 is unused (reset vector is in DDR3).
    logic clk_mem = 0;
    logic rst_mem = 1;
    initial begin
        void'($value$plusargs("mem_half=%d", mem_half));
        void'($value$plusargs("mem_phase=%d", mem_phase));
        #(mem_phase);
        forever #(mem_half) clk_mem = ~clk_mem;   // default pclk : clk = 2.5
    end
    // RMII link to the testbench host (sim/eth/rmii_host_model.sv): 50 MHz
    // reference clock, ARP/ICMP responder at 10.0.0.1, PHY model on MDIO
    logic       eth_clk = 0;
    initial begin
        void'($value$plusargs("eth_half=%d", eth_half));
        forever #(eth_half) eth_clk = ~eth_clk;
    end
    logic [1:0] eth_txd, eth_rxd;
    logic       eth_txen, eth_crs_dv, eth_mdc, eth_mdio_out, eth_mdio_oe, eth_mdio_in, eth_rst_n;
    rmii_host_model host (.pclk(eth_clk), .txd(eth_txd), .txen(eth_txen), .rxd(eth_rxd), .crs_dv(eth_crs_dv));
    mdio_phy_model  phy  (.mdc(eth_mdc), .mdio_out(eth_mdio_out), .mdio_oe(eth_mdio_oe), .mdio_in(eth_mdio_in));

    logic         ddr_reset_n, ddr_cke, ddr_odt, ddr_cs_n, ddr_ras_n, ddr_cas_n, ddr_we_n, ddr_init_done;
    logic [2:0]   ddr_ba;
    logic [13:0]  ddr_a;
    logic [127:0] ddr_dq_out, ddr_dq_in;
    logic [3:0]   ddr_dq_oe, ddr_dqs_oe;
    logic [15:0]  ddr_dm_out, ddr_dqs_out, ddr_dqs_in;
    int           ddr_errors, ddr_ref_count;
    logic         ddr_model_init_done;

    riscv_core_TopDdr3 #(
        .MEM_WORDS    (2048),
        .BASE_ADDR    (32'h0000_0000),
        .START_ADDR   (32'h83F0_0000),
        .UART_BAUD_DIV(BAUD_DIV),
        .CLOCK_FREQ_HZ(32'd27_000_000),
        .ICACHE_PREFETCH(ICACHE_PREFETCH),
        .DDR3_RECAL_ENABLE(DDR3_RECAL),
`ifdef DDR3_NOCAL
        .DDR3_CAL_ENABLE(0),
`endif
        .DDR3_RD_SEL  (42)
    ) dut (
        .i_clk           (clk),
        .i_rst           (rst),
        .i_clk_mem       (clk_mem),
        .i_rst_mem       (rst_mem),
        .o_gpio_out      (gpio_out),
        .o_success       (),
        .o_exit          (),
        .o_debug_pc      (debug_pc),
        .i_uart_rx       (uart_rx),
        .o_uart_tx       (uart_tx),
        .i_gpio_in       (32'b0),
        .o_ddr3_reset_n  (ddr_reset_n), .o_ddr3_cke(ddr_cke), .o_ddr3_odt(ddr_odt),
        .o_ddr3_cs_n     (ddr_cs_n), .o_ddr3_ras_n(ddr_ras_n), .o_ddr3_cas_n(ddr_cas_n), .o_ddr3_we_n(ddr_we_n),
        .o_ddr3_ba       (ddr_ba), .o_ddr3_a(ddr_a),
        .o_ddr3_dq_out   (ddr_dq_out), .o_ddr3_dq_oe(ddr_dq_oe), .o_ddr3_dm_out(ddr_dm_out),
        .o_ddr3_dqs_out  (ddr_dqs_out), .o_ddr3_dqs_oe(ddr_dqs_oe),
        .i_ddr3_dq_in    (ddr_dq_in), .i_ddr3_dqs_in(ddr_dqs_in),
        .o_ddr3_init_done(ddr_init_done),
        .o_spi_sclk      (sd_sclk), .o_spi_mosi(sd_mosi), .o_spi_cs_n(sd_cs_n), .i_spi_miso(sd_miso),
        .i_eth_clk       (eth_clk), .o_eth_txd(eth_txd), .o_eth_txen(eth_txen), .i_eth_rxd(eth_rxd), .i_eth_crs_dv(eth_crs_dv),
        .o_eth_mdc       (eth_mdc), .o_eth_mdio_out(eth_mdio_out), .o_eth_mdio_oe(eth_mdio_oe), .i_eth_mdio_in(eth_mdio_in),
        .o_eth_rst_n     (eth_rst_n)
    );
    wire sd_sclk, sd_mosi, sd_cs_n, sd_miso;
    sd_spi_model sd (.sclk(sd_sclk), .mosi(sd_mosi), .cs_n(sd_cs_n), .miso(sd_miso));

    ddr3_model mem (
        .clk(clk_mem), .rst(rst_mem), .rd_delay_slots(3'd0), .rd_odd_shift(1'b0),
        .reset_n(ddr_reset_n), .cke(ddr_cke), .cs_n(ddr_cs_n), .ras_n(ddr_ras_n), .cas_n(ddr_cas_n), .we_n(ddr_we_n),
        .ba(ddr_ba), .a(ddr_a),
        .dq_out(ddr_dq_out), .dq_oe(ddr_dq_oe), .dm_out(ddr_dm_out), .dqs_out(ddr_dqs_out), .dqs_oe(ddr_dqs_oe),
        .dq_in(ddr_dq_in), .dqs_in(ddr_dqs_in),
        .errors(ddr_errors), .ref_count(ddr_ref_count), .init_done(ddr_model_init_done)
    );
    always @(posedge clk_mem) if (rst_mem && !rst) rst_mem <= 0;
    always @(posedge clk_mem) if (ddr_errors != 0) begin
        $display("\n[tb_linux] DDR3 model reported %0d protocol errors", ddr_errors);
        $finish;
    end
`else
    riscv_core_Top #(
        .MEM_WORDS    (MEM_WORDS),
        .BASE_ADDR    (32'h8000_0000),
        .START_ADDR   (32'h83F0_0000),
        .UART_BAUD_DIV(BAUD_DIV),
        .CLOCK_FREQ_HZ(32'd27_000_000),
        .ENABLE_CACHE (ENABLE_CACHE),
        .ICACHE_BYTES (ICACHE_BYTES),
        .ICACHE_PREFETCH(ICACHE_PREFETCH),
        .DCACHE_BYTES (DCACHE_BYTES),
        .MEM_DELAY    (MEM_DELAY)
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
        .o_hub75_oe      (), .o_hub75_lat(), .o_hub75_clk(),
        .o_spi_sclk      (), .o_spi_mosi(), .o_spi_cs_n(), .i_spi_miso(1'b1)
    );

`endif

    string  image, dtb, boot;
    longint max_cycles, quiet_cycles, dtb_off, boot_off;
    longint cycles, last_uart_cycle;

    task automatic load_lanes(input string prefix, input longint off);
`ifdef DDR3
        $readmemh({prefix, "_0.hex"}, mem.mem0, off);
        $readmemh({prefix, "_1.hex"}, mem.mem1, off);
        $readmemh({prefix, "_2.hex"}, mem.mem2, off);
        $readmemh({prefix, "_3.hex"}, mem.mem3, off);
`else
        $readmemh({prefix, "_0.hex"}, dut.mem.mem0, off);
        $readmemh({prefix, "_1.hex"}, dut.mem.mem1, off);
        $readmemh({prefix, "_2.hex"}, dut.mem.mem2, off);
        $readmemh({prefix, "_3.hex"}, dut.mem.mem3, off);
`endif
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
        $display("[tb_linux] image=%s dtb=%s@%h boot=%s@%h max_cycles=%0d cache=%0d mem_delay=%0d",
                 image, dtb, dtb_off * 4 + 32'h8000_0000, boot, boot_off * 4 + 32'h8000_0000, max_cycles, ENABLE_CACHE, MEM_DELAY);
        cycles = 0;
        last_uart_cycle = 0;
        repeat (10) @(posedge clk);
        rst = 0;
    end

    // UART console: capture bytes as software pushes them into the TX FIFO.
    string input_after;
    string input_prompt;
    string out_tail;        // last few output characters, for +input_after / +input_prompt
    logic  input_armed;
    logic  prompt_wait;     // a line was sent: hold until input_prompt shows up
    logic  use_prompt;
    initial begin
        input_armed = 1'b1;
        out_tail    = "";
        prompt_wait = 1'b0;
        use_prompt  = 1'b0;
        if ($value$plusargs("input_after=%s", input_after)) input_armed = 1'b0;
        if ($value$plusargs("input_prompt=%s", input_prompt)) use_prompt = 1'b1;
    end
    always @(posedge clk) begin
        if (!rst && dut.uart.do_tx_push) begin
            $write("%c", dut.uart.wbyte);
            $fflush();
            last_uart_cycle = cycles;
            if (!input_armed || prompt_wait) begin
                out_tail = {out_tail, string'(dut.uart.wbyte)};
                if (out_tail.len() > 64) out_tail = out_tail.substr(out_tail.len() - 64, out_tail.len() - 1);
                if (!input_armed && out_tail.len() >= input_after.len()
                        && out_tail.substr(out_tail.len() - input_after.len(), out_tail.len() - 1) == input_after) begin
                    input_armed = 1'b1;
                    $display("\n[tb_linux] input trigger \"%s\" seen at cycle %0d", input_after, cycles);
                end
                if (prompt_wait && out_tail.len() >= input_prompt.len()
                        && out_tail.substr(out_tail.len() - input_prompt.len(), out_tail.len() - 1) == input_prompt) begin
                    prompt_wait = 1'b0;
                end
            end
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

    // Interrupt trace (+irq_from=<cycle>): every interrupt trap taken.
    longint irq_from;
    initial begin
        irq_from = -1;
        void'($value$plusargs("irq_from=%d", irq_from));
    end
    always @(posedge clk) begin
        if (irq_from >= 0 && cycles >= irq_from && !rst && dut.core.mem_exc && dut.core.mem_exc_cause[31])
            $display("\n[irq] cycle %0d pc=%h cause=%h priv=%0d mip=%h mie=%h", cycles,
                     dut.core.mem_reg_pc, dut.core.mem_exc_cause, dut.core.csr.priv, dut.core.csr.mip, dut.core.csr.mie);
    end

    // UART / PLIC register access trace (+io_from=<cycle>).
    longint io_from;
    initial begin
        io_from = -1;
        void'($value$plusargs("io_from=%d", io_from));
    end
    always @(posedge clk) begin
        if (io_from >= 0 && cycles >= io_from && !rst) begin
            if (dut.uart_bus.valid && dut.uart_bus.ready)
                $display("\n[io] cycle %0d UART %s reg=%0d data=%h (ier=%h thre_pending=%b tx_empty=%b rx_valid=%b irq=%b)", cycles,
                         dut.uart_bus.we ? "W" : "R", dut.uart_bus.addr[2:0], dut.uart_bus.we ? dut.uart.wbyte : dut.uart.read_byte,
                         dut.uart.ier, dut.uart.thre_pending, dut.uart.tx_empty, dut.uart.rx_valid, dut.uart_interrupt);
            if (dut.plic_bus.valid && dut.plic_bus.ready)
                $display("\n[io] cycle %0d PLIC %s off=%h data=%h (pending=%h claimed=%h en_s=%h eip_s=%b)", cycles,
                         dut.plic_bus.we ? "W" : "R", dut.plic_bus.addr[21:0], dut.plic_bus.we ? dut.plic_bus.wdata : dut.g_plic.plic.rdata,
                         dut.g_plic.plic.pending, dut.g_plic.plic.claimed, dut.g_plic.plic.enable_s, dut.g_plic.plic.o_eip_s);
        end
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
            if (input_armed && !prompt_wait && input_bytes.size() != 0 && cycles >= next_send) begin
                byte b;
                b = input_bytes.pop_front();
                send_byte(b);
                next_send = cycles + input_gap;
                if (use_prompt && b == 8'h0A) begin
                    out_tail    = "";
                    prompt_wait = 1'b1;
                end
            end
        end
    end

    // ---- Spike lock-step co-simulation (+cosim) ----
    // Every retired instruction (WB) and every trap (MEM) is handed to
    // Spike, which steps once and compares (see cosim.cpp). When both a
    // retire and a trap show up in the same cycle the retire belongs to
    // the older instruction, so it is processed first.
    //   +cosim              enable
    //   +cosim_log=<file>   Spike's own commit log (--log-commits format)
    //   +cosim_isa=<str>    ISA string (default rv32imac_zicsr_zifencei_zicntr)
    import "DPI-C" function int  cosim_init(input string isa, input longint mem_base, input longint mem_size,
                                            input longint start_pc, input string log_path, input int verbose);
    import "DPI-C" function int  cosim_load_lanes(input string prefix, input longint word_off);
    import "DPI-C" function int  cosim_retire(input int pc, input int inst, input int priv, input int rd_we, input int rd,
                                              input int rd_val, input int mem_re, input int mem_we, input int mem_addr,
                                              input int mem_wdata, input int mem_wmask, input int csr_we, input int csr_addr,
                                              input int csr_wdata, input longint mtime);
    import "DPI-C" function int  cosim_trap(input int pc, input int inst, input int priv, input int cause, input int tval,
                                            input int target, input longint mtime);
    import "DPI-C" function void cosim_finish();

    logic  cosim_en;
    string cosim_log, cosim_isa;
    initial begin
        cosim_en  = $test$plusargs("cosim");
        cosim_log = "";
        cosim_isa = "rv32imac_zicsr_zifencei_zicntr";
        void'($value$plusargs("cosim_log=%s", cosim_log));
        void'($value$plusargs("cosim_isa=%s", cosim_isa));
        if (cosim_en) begin
            #1;  // after the image plusargs are parsed by the main initial block
            if (cosim_init(cosim_isa, 64'h8000_0000, 64'(MEM_WORDS) * 4, 64'h83F0_0000, cosim_log, 0) != 0) $fatal(1, "cosim_init failed");
            if (image != "" && cosim_load_lanes(image, 0) != 0)      $fatal(1, "cosim: image load failed");
            if (dtb   != "" && cosim_load_lanes(dtb, dtb_off) != 0)  $fatal(1, "cosim: dtb load failed");
            if (boot  != "" && cosim_load_lanes(boot, boot_off) != 0) $fatal(1, "cosim: boot load failed");
        end
    end

    always @(posedge clk) begin
        if (cosim_en && !rst) begin
            if (dut.core.wb_reg_valid) begin
                if (cosim_retire(dut.core.wb_reg_pc, dut.core.wb_reg_inst, dut.core.wb_reg_priv,
                                 dut.core.wb_reg_rf_wen == 1'd1, dut.core.wb_reg_wb_addr, dut.core.wb_reg_wb_data,
                                 dut.core.wb_reg_mem_re, dut.core.wb_reg_mem_we, dut.core.wb_reg_mem_addr,
                                 dut.core.wb_reg_mem_wdata, dut.core.wb_reg_mem_wmask,
                                 dut.core.wb_reg_csr_we, dut.core.wb_reg_csr_addr, dut.core.wb_reg_csr_wdata,
                                 dut.clint.mtime) != 0) begin
                    $display("[tb_linux] cosim mismatch at cycle %0d", cycles);
                    $finish;
                end
            end
            if (dut.core.mem_exc) begin
                if (cosim_trap(dut.core.mem_reg_pc, dut.core.mem_reg_inst, dut.core.csr.priv,
                               dut.core.mem_exc_cause, dut.core.mem_exc_tval, dut.core.csr_trap_target,
                               dut.clint.mtime) != 0) begin
                    $display("[tb_linux] cosim mismatch (trap) at cycle %0d", cycles);
                    $finish;
                end
            end
        end
    end

    final begin
        $display("[tb_linux] cycles=%0d instret=%0d", cycles, dut.core.csr.minstret);
        if (cosim_en) cosim_finish();
    end
endmodule
