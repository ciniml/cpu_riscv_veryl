// Behavioural native-SD (4-bit) card model for verifying SdHostCtrl
// (src/sd_host_ctrl.veryl). Speaks SD bus mode, NOT SPI: it samples the
// host's 48-bit commands on the CMD line (checking CRC7), drives responses
// back on CMD, and on a read command drives a 512-byte block on the 4-bit
// DAT bus (MSB-nibble first) with per-line CRC16.
//
// Wiring (the testbench models the shared open nets): the model receives
// the CMD/DAT nets and drives cmd_out/dat_out with cmd_oe/dat_oe; the
// testbench muxes host-drive vs model-drive vs pull-up.
//
// Timing matches SdHostCtrl: the host drives on the SDCLK falling edge and
// samples on the rising edge, so the model samples the command on posedge
// sdclk and updates its own outputs on negedge sdclk (stable by the next
// rising edge the host samples on).
//
// Backing store: one byte per line hex via INIT_FILE ($readmemh), block N =
// bytes [N*512 .. N*512+511]. Block-addressed (SDHC): CMD17 arg = block.
`ifndef SD_4BIT_MODEL_SV
`define SD_4BIT_MODEL_SV
module sd_4bit_model #(
    parameter int BLOCKS    = 4096,          // 2 MiB backing store
    parameter     INIT_FILE = ""
) (
    input  logic       sdclk,
    input  logic       cmd_in,               // CMD net (host or model driven)
    input  logic [3:0] dat_in,               // DAT net
    output logic       cmd_out,
    output logic       cmd_oe,
    output logic [3:0] dat_out,
    output logic       dat_oe
);
    localparam int BYTES = BLOCKS * 512;
    reg [7:0] mem [0:BYTES-1];

    initial begin
        for (int i = 0; i < BYTES; i++) mem[i] = 8'h00;
        if (INIT_FILE != "") begin
            $readmemh(INIT_FILE, mem);
            $display("[sd4] loaded %s", INIT_FILE);
        end
    end

    // ---- CRC helpers ----
    function automatic [6:0] crc7_next(input [6:0] c, input bit b);
        bit inb;
        begin
            inb = b ^ c[6];
            crc7_next = {c[5:0], 1'b0} ^ (inb ? 7'h09 : 7'h00);
        end
    endfunction
    function automatic [15:0] crc16_next(input [15:0] c, input bit b);
        bit inb;
        begin
            inb = b ^ c[15];
            crc16_next = {c[14:0], 1'b0} ^ (inb ? 16'h1021 : 16'h0000);
        end
    endfunction

    // ---- receive path (sample the host command on posedge) ----
    typedef enum int { R_IDLE, R_CMD, R_GAP, R_RESP, R_DATA } rstate_e;
    rstate_e rstate = R_IDLE;

    reg [47:0] cmd_sh;
    int        cmd_bits;
    reg [5:0]  cmd_idx;
    reg [31:0] cmd_arg;
    reg [6:0]  crc7_rx;

    // response / data drive state (consumed by the negedge output block)
    reg [135:0] resp_sh;
    int         resp_len;
    int         resp_cnt;
    int         gap_cnt;

    // data block send
    reg [7:0]   blk [0:511];
    int         data_nib;      // 0..(1024+16) : data nibbles then CRC
    reg [15:0]  crc16_tx [0:3];
    reg [3:0]   dat_drive;
    bit         sending_data;
    bit         sending_resp;
    bit         acmd;          // previous command was CMD55

    // Build a 48-bit response {0,0,idx/rsv, payload(32), crc7, 1}.
    function automatic [47:0] make_r1(input [5:0] idx, input [31:0] status);
        reg [6:0] c; reg [47:0] f; int i;
        begin
            f = {2'b00, idx, status, 7'h00, 1'b1};
            c = 0;
            for (i = 47; i >= 8; i--) c = crc7_next(c, f[i]);
            make_r1 = {f[47:8], c, 1'b1};
        end
    endfunction

    // R3 (OCR) and R7 use fixed CRC 7'h7f per spec but hosts ignore it here.
    function automatic [47:0] make_raw(input [5:0] idx, input [31:0] payload);
        make_raw = {2'b00, idx, payload, 7'h7f, 1'b1};
    endfunction

    task automatic load_block(input [31:0] block);
        int base; int i;
        begin
            base = block * 512;
            for (i = 0; i < 512; i++) blk[i] = (base + i < BYTES) ? mem[base + i] : 8'h00;
        end
    endtask

    // Decode a completed command and set up the response / data.
    // Verify the CRC7 the host sent over the 40-bit command header.
    function automatic bit cmd_crc_ok;
        reg [6:0] c; int i;
        begin
            c = 0;
            for (i = 47; i >= 8; i--) c = crc7_next(c, cmd_sh[i]);
            cmd_crc_ok = (c == cmd_sh[7:1]);
        end
    endfunction

    task automatic handle_cmd;
        begin
            cmd_idx = cmd_sh[45:40];
            cmd_arg = cmd_sh[39:8];
            if (!cmd_crc_ok()) begin
                $display("[sd4] BAD CRC7 on cmd %0d (got %h)", cmd_sh[45:40], cmd_sh[7:1]);
                sending_resp = 1'b0;
                sending_data = 1'b0;
                return;
            end
            resp_cnt = 0;
            gap_cnt  = 0;
            sending_resp = 1'b1;
            sending_data = 1'b0;
            case (cmd_idx)
                6'd0:  sending_resp = 1'b0;                 // GO_IDLE: no response
                6'd8:  begin resp_sh = make_raw(6'd8, {20'b0, 4'h1, 8'haa}); resp_len = 48; end // R7 echo
                6'd55: begin resp_sh = make_r1(6'd55, 32'h0000_0120); resp_len = 48; acmd = 1'b1; end
                6'd41: begin resp_sh = make_raw(6'h3f, 32'hC0FF_8000); resp_len = 48; end // ACMD41 R3, ready+CCS
                6'd2:  begin resp_sh = {2'b00, 6'h3f, 120'hAABBCCDDEEFF00112233445566778, 8'h01}; resp_len = 136; end // R2 CID
                6'd3:  begin resp_sh = make_raw(6'd3, {16'h0001, 16'h0500}); resp_len = 48; end // R6 RCA=1
                6'd7:  begin resp_sh = make_r1(6'd7, 32'h0000_0700); resp_len = 48; end // select
                6'd6:  begin resp_sh = make_r1(6'd6, 32'h0000_0900); resp_len = 48; end // ACMD6 bus width
                6'd9:  begin resp_sh = {2'b00, 6'h3f, 120'h0, 8'h01}; resp_len = 136; end // CSD
                6'd16: begin resp_sh = make_r1(6'd16, 32'h0000_0900); resp_len = 48; end
                6'd17: begin
                    resp_sh = make_r1(6'd17, 32'h0000_0900); resp_len = 48;
                    load_block(cmd_arg);
                    sending_data = 1'b1;
                end
                default: begin resp_sh = make_r1(cmd_idx, 32'h0000_0900); resp_len = 48; end
            endcase
            if (cmd_idx != 6'd55) acmd = 1'b0;
        end
    endtask

    // ---- sampling / FSM on the rising SDCLK edge ----
    always @(posedge sdclk) begin
        case (rstate)
            R_IDLE: begin
                if (cmd_in == 1'b0) begin        // start bit of a command
                    cmd_sh   = {47'b0, 1'b0};
                    cmd_bits = 1;
                    rstate   = R_CMD;
                end
            end
            R_CMD: begin
                cmd_sh   = {cmd_sh[46:0], cmd_in};
                cmd_bits = cmd_bits + 1;
                if (cmd_bits == 48) begin
                    handle_cmd();
                    rstate  = sending_resp ? R_GAP : R_IDLE;
                    gap_cnt = 0;
                end
            end
            R_GAP: begin
                gap_cnt = gap_cnt + 1;
                if (gap_cnt >= 2) begin          // Ncr
                    resp_cnt = 0;
                    rstate   = R_RESP;
                end
            end
            R_RESP: begin
                resp_cnt = resp_cnt + 1;
                if (resp_cnt == resp_len) begin
                    if (sending_data) begin
                        data_nib = -2;           // -2,-1: gap before data start bit
                        rstate   = R_DATA;
                    end else begin
                        rstate = R_IDLE;
                    end
                end
            end
            R_DATA: begin
                data_nib = data_nib + 1;
                // Return to idle right after the last CRC nibble (the host
                // reads 1024 data + 16 CRC = 1040 nibbles and does not clock
                // an end bit); needing an extra edge would steal it from the
                // next command and desync a multi-block read.
                if (data_nib == (1024 + 16)) rstate = R_IDLE;
            end
            default: rstate = R_IDLE;
        endcase
    end

    // ---- drive outputs on the falling SDCLK edge ----
    // cmd_out during R_RESP, dat_out during R_DATA.
    always @(negedge sdclk) begin
        // CMD response bit (MSB first). resp_cnt has been advanced on the
        // preceding posedge to the index of the bit to present next.
        if (rstate == R_RESP && resp_cnt < resp_len) begin
            cmd_oe  = 1'b1;
            cmd_out = resp_sh[resp_len - 1 - resp_cnt];
        end else begin
            cmd_oe  = 1'b0;
            cmd_out = 1'b1;
        end

        // DAT data: start bit (0000), 1024 data nibbles, 16 CRC nibbles,
        // end bit (1111).
        if (rstate == R_DATA && data_nib >= -1) begin
            dat_oe = 1'b1;
            if (data_nib == -1) begin
                dat_out = 4'b0000;               // start bit
                for (int l = 0; l < 4; l++) crc16_tx[l] = 16'h0000;
            end else if (data_nib < 1024) begin
                automatic int byte_i = data_nib >> 1;
                automatic logic [3:0] nib =
                    (data_nib[0] == 1'b0) ? blk[byte_i][7:4] : blk[byte_i][3:0];
                dat_out = nib;
                for (int l = 0; l < 4; l++) crc16_tx[l] = crc16_next(crc16_tx[l], nib[l]);
            end else if (data_nib < 1040) begin
                automatic int k = data_nib - 1024;   // 0..15, MSB first
                for (int l = 0; l < 4; l++) dat_out[l] = crc16_tx[l][15 - k];
            end else begin
                dat_out = 4'b1111;               // end bit
            end
        end else begin
            dat_oe  = 1'b0;
            dat_out = 4'b1111;
        end
    end

    initial begin
        cmd_oe = 1'b0; cmd_out = 1'b1; dat_oe = 1'b0; dat_out = 4'b1111; acmd = 1'b0;
    end
endmodule

`endif
