// Tang Nano 9K (Pmod baseboard) FPGA wrapper around the Veryl-generated
// `riscv_core_Top`. Exposes the on-board LEDs as the GPIO output and uses
// button S2 as a synchronous reset.
`default_nettype none

module top(
    input  wire        clock,

    // Reset button (active-low on Tang Nano 9K)
    input  wire        button_s2,

    // On-board LEDs (active-low)
    output logic [5:0] led,

    // UART (Pmod baseboard, pins 17/18 — same assignment as the
    // seccamp_riscv_cpu Tang Nano 9K Pmod boards)
    input  wire        uart_rx,
    output logic       uart_tx,

    // Optional debug pins (Pmod)
    output logic [5:0] debug_out
);
    assign debug_out = '0;

    // 3-stage synchronizer + invert (button is active-low → reset_in active-high)
    logic [2:0] reset_button_q = '1;
    always_ff @(posedge clock) begin
        reset_button_q <= {!button_s2, reset_button_q[2:1]};
    end

    logic reset;
    reset_seq u_reset_seq (
        .clock     (clock),
        .reset_in  (reset_button_q[0]),
        .reset_out (reset)
    );

    logic [31:0] core_gpio_out;
    logic [31:0] core_debug_pc;
    logic        core_success;
    logic        core_exit;

    // Stop the clock once `o_exit` fires so the LEDs freeze on the final value.
    logic cpu_halt = 1'b0;
    always_ff @(posedge clock) begin
        if (reset) begin
            cpu_halt <= 1'b0;
        end else if (core_exit) begin
            cpu_halt <= 1'b1;
        end
    end

    logic cpu_clock;
    assign cpu_clock = clock && !cpu_halt;

    // The on-board LEDs are active-low.
    assign led = ~core_gpio_out[5:0];

    // Memory init image. Synthesis runs in build/<target>/ so paths are
    // relative to that directory. We use the per-byte-lane hex files
    // (bootrom_0.hex .. bootrom_3.hex) so Gowin can initialise each
    // 8-bit BSRAM lane directly without unrolling a > 2000-iteration loop.
    riscv_core_Top #(
        .MEM_WORDS       (2048),
        .BASE_ADDR       (32'h00000000),
        .INIT_FILE       (""),
        .INIT_FILE_LANE0 ("../../src/sw/bootrom_0.hex"),
        .INIT_FILE_LANE1 ("../../src/sw/bootrom_1.hex"),
        .INIT_FILE_LANE2 ("../../src/sw/bootrom_2.hex"),
        .INIT_FILE_LANE3 ("../../src/sw/bootrom_3.hex"),
        // 27 MHz on-board clock / 115200 baud ≈ 234.
        .UART_BAUD_DIV   (234),
        // CPU clock frequency exposed via SysInfo FREQ register.
        .CLOCK_FREQ_HZ   (32'd27_000_000)
    ) u_core (
        .i_clk      (cpu_clock     ),
        .i_rst      (reset         ),
        .o_gpio_out (core_gpio_out ),
        .o_success  (core_success  ),
        .o_exit     (core_exit     ),
        .o_debug_pc (core_debug_pc ),
        .i_uart_rx  (uart_rx       ),
        .o_uart_tx  (uart_tx       )
    );
endmodule

`default_nettype wire
