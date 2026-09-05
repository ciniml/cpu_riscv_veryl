// Behavioural SD/MMC card in SPI mode, for Verilator. Enough of the
// protocol for the bootrom's block reader: CMD0 / CMD8 / CMD58 / CMD55 /
// ACMD41 / CMD16 / CMD17 / CMD18 / CMD12, SDHC (block = 512 bytes, byte
// address = block << 9). Backing store loaded from a hex image (one byte
// per line, $readmemh) via the +sd=<prefix> plusarg -> <prefix>.hex, or
// set INIT_FILE. Unwritten bytes read 0.
//
// SPI mode 0: SCLK idles low, MISO changes on the falling edge, MOSI is
// sampled on the rising edge, MSB first. The master drives o_sclk/o_mosi/
// o_cs_n; we drive i_miso. Held high (0xFF) when idle / not selected.
//
// This is a simulation model only (never synthesised).
module sd_spi_model #(
    parameter int BLOCKS   = 65536,          // 32 MiB backing store
    parameter     INIT_FILE = ""
) (
    input  wire sclk,
    input  wire mosi,
    input  wire cs_n,
    output wire miso
);
    localparam int BYTES = BLOCKS * 512;
    reg [7:0] mem [0:BYTES-1];

    wire miso_comb;
    assign miso = miso_comb;
    string sd_prefix;
    initial begin
        for (int i = 0; i < BYTES; i++) mem[i] = 8'h00;
        if (INIT_FILE != "") begin
            $readmemh(INIT_FILE, mem);
            $display("[sd] loaded %s", INIT_FILE);
        end else if ($value$plusargs("sd=%s", sd_prefix)) begin
            $readmemh({sd_prefix, ".hex"}, mem);
            $display("[sd] loaded %s.hex", sd_prefix);
        end
    end

    // Bit-level shift on the SPI clock. `bitcnt` counts bits within the
    // current byte; a byte completes on the 8th rising edge.
    reg [7:0] rx_sh;
    reg [7:0] tx_sh;
    reg [3:0] bitcnt;

    // Command assembly
    reg [7:0] cmd_buf [0:5];
    integer   cmd_idx;
    reg       acmd;            // next command is an ACMD (CMD55 seen)
    reg       in_cmd;

    // Response / data engine: a FIFO of bytes to send back on MISO.
    // Large enough for a 512-byte block + token + CRC with margin.
    localparam int TXQ = 600;
    reg [7:0] txq [0:TXQ-1];
    integer   tx_head, tx_tail;   // dequeue at head, enqueue at tail

    task push(input [7:0] b);
        txq[tx_tail] = b;
        tx_tail = (tx_tail + 1) % TXQ;
    endtask

    function bit txq_empty();
        return (tx_head == tx_tail);
    endfunction

    // Queue a single-block data packet for `block`.
    task queue_block(input [31:0] block);
        integer i;
        integer base;
        base = block * 512;
        push(8'hFE);                       // start token
        for (i = 0; i < 512; i++) begin
            if (base + i < BYTES) push(mem[base + i]);
            else                  push(8'h00);
        end
        push(8'h00);                       // CRC hi (ignored)
        push(8'h00);                       // CRC lo
    endtask

    reg [31:0] read_block;                 // for CMD18 multiblock
    reg        multi;

    task handle_command;
        reg [7:0] c;
        reg [31:0] arg;
        c   = cmd_buf[0] & 8'h3f;
        arg = {cmd_buf[1], cmd_buf[2], cmd_buf[3], cmd_buf[4]};
        // A short gap before the response byte (cards insert 1+ NCR bytes).
        push(8'hFF);
        if (acmd && c == 41) begin         // ACMD41 -> ready (R1 = 0x00)
            push(8'h00);
            acmd = 1'b0;
        end else begin
            case (c)
                8'd0:  push(8'h01);                    // CMD0 GO_IDLE -> idle
                8'd8:  begin                           // CMD8 SEND_IF_COND -> R7
                    push(8'h01); push(8'h00); push(8'h00); push(8'h01); push(8'haa);
                end
                8'd55: begin push(8'h01); acmd = 1'b1; end   // CMD55 APP_CMD
                8'd58: begin                           // CMD58 READ_OCR -> R3
                    push(8'h00); push(8'h40); push(8'hff); push(8'h80); push(8'h00);
                end                                    // OCR bit30 = CCS (SDHC)
                8'd16: push(8'h00);                    // CMD16 SET_BLOCKLEN -> ok
                8'd17: begin push(8'h00); queue_block(arg); end        // READ_SINGLE
                8'd18: begin push(8'h00); read_block = arg; multi = 1'b1; queue_block(arg); end
                8'd12: begin push(8'h00); multi = 1'b0; end            // STOP_TRANSMISSION
                default: push(8'h04);                  // illegal command
            endcase
            if (c != 55) acmd = 1'b0;
        end
    endtask

    // Sample MOSI on the rising edge; assemble bytes and commands.
    always @(posedge sclk) begin
        if (!cs_n) begin
            rx_sh  = {rx_sh[6:0], mosi};
            bitcnt = bitcnt + 4'd1;
            if (bitcnt == 4'd8) begin
                bitcnt = 4'd0;
                // A command starts with a byte whose top two bits are 01.
                if (!in_cmd) begin
                    if (rx_sh[7:6] == 2'b01) begin
                        in_cmd  = 1'b1;
                        cmd_idx = 0;
                        cmd_buf[0] = rx_sh;
                        cmd_idx = 1;
                    end
                end else begin
                    cmd_buf[cmd_idx] = rx_sh;
                    cmd_idx = cmd_idx + 1;
                    if (cmd_idx == 6) begin
                        in_cmd = 1'b0;
                        handle_command();
                        // CMD18 keeps streaming blocks until CMD12; queue
                        // the next block whenever the master keeps clocking.
                    end
                end
            end
        end
    end

    // TX: MISO is the MSB of tx_cur, presented combinationally (mode-0
    // needs the first bit valid before the first rising edge). tx_cur is
    // loaded at CS assert and reloaded on each byte boundary; it shifts
    // left on every falling edge so the next bit is ready for the next
    // rising edge.
    reg [7:0] tx_cur;
    reg [3:0] tx_bit;

    task next_tx_byte;
        if (!txq_empty()) begin
            tx_cur  = txq[tx_head];
            tx_head = (tx_head + 1) % TXQ;
        end else begin
            tx_cur = 8'hff;
            if (multi) begin              // multiblock: stream the next block
                read_block = read_block + 1;
                queue_block(read_block);
            end
        end
    endtask

    always @(negedge cs_n) begin          // card selected: preload first byte
        tx_bit = 4'd0;
        next_tx_byte();
    end

    always @(negedge sclk) begin
        if (!cs_n) begin
            if (tx_bit == 4'd7) begin
                tx_bit = 4'd0;
                next_tx_byte();           // present next byte's MSB
            end else begin
                tx_cur = {tx_cur[6:0], 1'b0};
                tx_bit = tx_bit + 4'd1;
            end
        end
    end

    assign miso_comb = cs_n ? 1'b1 : tx_cur[7];

    initial begin
        rx_sh = 0; tx_sh = 0; bitcnt = 0; cmd_idx = 0; acmd = 0; in_cmd = 0;
        tx_head = 0; tx_tail = 0; read_block = 0; multi = 0; tx_cur = 8'hff; tx_bit = 0;
    end
endmodule
