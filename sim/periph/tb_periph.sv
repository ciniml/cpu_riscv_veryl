// Verilated top for the Spike-driven simulation (sim/periph/main.cpp):
// SimPeriph (DMemDecoder + UART/CLINT/PLIC/EthMac/GPIO/SysInfo) plus the
// RMII host (ARP/ICMP responder) and the MDIO PHY model. No timing
// constructs: the C++ side toggles clk / eth_clk and drives the bus.
/* verilator lint_off PINMISSING */
/* verilator lint_off UNUSEDSIGNAL */
module tb_periph (
    input  logic        clk,
    input  logic        rst,
    input  logic        eth_clk,
    // bus master side (from Spike's MMIO accesses)
    input  logic        bus_valid,
    input  logic        bus_we,
    input  logic [31:0] bus_addr,
    input  logic [31:0] bus_wdata,
    input  logic [3:0]  bus_wstrb,
    output logic        bus_ready,
    output logic        bus_rvalid,
    output logic [31:0] bus_rdata,
    // to the ISS
    output logic        msip, mtip, meip, seip,
    output logic [63:0] mtime,
    // console
    input  logic        uart_rx,
    output logic        uart_tx,
    output logic        uart_push,     // a byte was pushed into the UART TX FIFO this cycle
    output logic [7:0]  uart_byte,
    output logic [31:0] gpio_out,
    // host model statistics
    output int          host_rx_frames,
    output int          host_rx_bad
);
    logic [1:0] eth_txd, eth_rxd;
    logic       eth_txen, eth_crs_dv, eth_mdc, eth_mdio_out, eth_mdio_oe, eth_mdio_in, eth_rst_n;

    riscv_core_SimPeriph #(
        .UART_BAUD_DIV(8),
        .CLOCK_FREQ_HZ(32'd27_000_000)
    ) dut (
        .i_clk(clk), .i_rst(rst),
        .i_bus_valid(bus_valid), .i_bus_we(bus_we), .i_bus_addr(bus_addr), .i_bus_wdata(bus_wdata), .i_bus_wstrb(bus_wstrb),
        .o_bus_ready(bus_ready), .o_bus_rvalid(bus_rvalid), .o_bus_rdata(bus_rdata),
        .o_msip(msip), .o_mtip(mtip), .o_meip(meip), .o_seip(seip), .o_mtime(mtime),
        .i_uart_rx(uart_rx), .o_uart_tx(uart_tx), .o_gpio_out(gpio_out), .i_gpio_in(32'b0),
        .i_eth_clk(eth_clk), .o_eth_txd(eth_txd), .o_eth_txen(eth_txen), .i_eth_rxd(eth_rxd), .i_eth_crs_dv(eth_crs_dv),
        .o_eth_mdc(eth_mdc), .o_eth_mdio_out(eth_mdio_out), .o_eth_mdio_oe(eth_mdio_oe), .i_eth_mdio_in(eth_mdio_in),
        .o_eth_rst_n(eth_rst_n)
    );

    // console tap: the byte software pushes into the TX FIFO (same as tb_linux)
    assign uart_push = dut.uart.do_tx_push;
    assign uart_byte = dut.uart.wbyte;

    rmii_host_model host (.pclk(eth_clk), .txd(eth_txd), .txen(eth_txen), .rxd(eth_rxd), .crs_dv(eth_crs_dv));
    mdio_phy_model  phy  (.mdc(eth_mdc), .mdio_out(eth_mdio_out), .mdio_oe(eth_mdio_oe), .mdio_in(eth_mdio_in));
    assign host_rx_frames = host.rx_frames;
    assign host_rx_bad    = host.rx_bad;
endmodule
