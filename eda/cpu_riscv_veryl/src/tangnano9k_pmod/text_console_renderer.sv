// 1280x720 character console renderer.
//
// Replaces test_pattern_generator.sv. Drives the same video_data/de/hsync/
// vsync interface that dvi_out expects.
//
// Architecture:
//   - dual-port dual-clock char RAM
//       port A (cpu_clk):  R/W from the Veryl TextConsole peripheral
//       port B (pix_clk):  read-only by the renderer
//   - 8x8 ASCII font ROM (init via $readmemh) at pixel clock
//   - 1280x720 timing generator
//   - 3-cycle pipeline:
//        cyc 0: compute char RAM address from active-region coords; latch
//               glyph_x / glyph_y / hsync / vsync / in_render flags
//        cyc 1: char RAM dout valid → font ROM address; pipeline stage 1
//        cyc 2: font ROM dout valid → pixel → output
//     hsync/vsync/de are delayed 2 cycles to stay aligned with video_data.
//
// Console geometry (defaults):
//   40 cols × 22 rows, 32×32 px effective glyph (8×8 base × 4×).
//   Horizontal: 40 × 32 = 1280 px (exact fit).
//   Vertical:   22 × 32 = 704 px → centered with 8 px top/bottom margin.
//   Cell stride: 128 bytes per row (CPU addr =
//                base + (row<<7) + (col<<1) + plane;  plane 0=char, 1=attr).
//
// Color attribute: 1 byte per cell, stored alongside the char in a parallel
// attr_ram. Layout: bits[7:4]=bg, bits[3:0]=fg, each a 4-bit IRGB index
// (bit3=intensity, bit2=R, bit1=G, bit0=B). The 16-color palette is
// resolved combinationally per pixel via `palette_rgb`.
`default_nettype none

module text_console_renderer #(
    parameter int HSYNC   = 40,
    parameter int HBACK   = 220,
    parameter int HACTIVE = 1280,
    parameter int HFRONT  = 110,
    parameter int VSYNC   = 5,
    parameter int VBACK   = 20,
    parameter int VACTIVE = 720,
    parameter int VFRONT  = 5,

    parameter int COLS    = 40,    // visible columns
    parameter int ROWS    = 22,    // visible rows
    parameter int V_MARGIN_TOP = 8, // pixel rows of blank above the console

    parameter        FONT_PATH = ""
)(
    // CPU-clock-domain write port (1-cycle pulse).
    // char_addr[0]    selects the plane (0=char, 1=attr).
    // char_addr[11:1] is the cell index = (row << 6) | col.
    input  wire        cpu_clk,
    input  wire        cpu_rst,
    input  wire        char_we,
    input  wire [11:0] char_addr,
    input  wire [7:0]  char_data,

    // Pixel-clock-domain
    input  wire        pix_clk,
    input  wire        pix_rst,

    output logic [23:0] video_data,
    output logic        video_de,
    output logic        video_hsync,
    output logic        video_vsync
);

    localparam int HTOTAL = HSYNC + HBACK + HACTIVE + HFRONT;  // 1650
    localparam int VTOTAL = VSYNC + VBACK + VACTIVE + VFRONT;  // 750
    localparam int HCOUNTER_BITS = $clog2(HTOTAL);
    localparam int VCOUNTER_BITS = $clog2(VTOTAL);

    localparam int RENDER_HEIGHT = ROWS * 32;  // 704

    // ------------------------------------------------------------------
    // Character RAM + Attribute RAM — two parallel dual-port dual-clock
    // BSRAMs sharing the same 11-bit cell address. CPU writes target one
    // plane at a time; the pixel side reads both in parallel each cycle.
    //
    // The pixel-side read uses a combinational address with a registered
    // output (single-cycle latency). DO NOT register the address — adding
    // an input register skews the BRAM output relative to the glyph_x
    // pipeline and produces visible character/sub-pixel misalignment.
    // ------------------------------------------------------------------
    (* ram_style = "block" *) reg [7:0] char_ram [0:2047];
    (* ram_style = "block" *) reg [7:0] attr_ram [0:2047];

    wire [10:0] cpu_cell_addr  = char_addr[11:1];
    wire        cpu_plane_attr = char_addr[0];   // 0=char, 1=attr

    // Port A: CPU clock, write only — split per plane.
    always_ff @(posedge cpu_clk) begin
        if (char_we && !cpu_plane_attr) begin
            char_ram[cpu_cell_addr] <= char_data;
        end
    end
    always_ff @(posedge cpu_clk) begin
        if (char_we && cpu_plane_attr) begin
            attr_ram[cpu_cell_addr] <= char_data;
        end
    end

    // Port B: pixel clock, read only (combinational addr, registered dout).
    logic [7:0] char_ram_doutb;
    logic [7:0] attr_ram_doutb;

    // ------------------------------------------------------------------
    // Font ROM — 128 chars × 8 rows × 1 byte/row = 1024 B.
    // Initialised from fonts_ascii.hex (one byte per line, MSB = leftmost).
    // Same combinational-addr / registered-dout pattern as the char RAM.
    // ------------------------------------------------------------------
    (* rom_style = "block" *) reg [7:0] font_rom [0:1023];
    initial begin
        if (FONT_PATH != "") begin
            $readmemh(FONT_PATH, font_rom);
        end
    end

    logic [7:0] font_rom_dout;

    // ------------------------------------------------------------------
    // Free-running 1280x720 timing generator (pixel clock domain).
    // ------------------------------------------------------------------
    logic [HCOUNTER_BITS-1:0] hcounter;
    logic [VCOUNTER_BITS-1:0] vcounter;
    always_ff @(posedge pix_clk) begin
        if (pix_rst) begin
            hcounter <= '0;
            vcounter <= '0;
        end else if (hcounter == HTOTAL - 1) begin
            hcounter <= '0;
            if (vcounter == VTOTAL - 1) begin
                vcounter <= '0;
            end else begin
                vcounter <= vcounter + VCOUNTER_BITS'(1);
            end
        end else begin
            hcounter <= hcounter + HCOUNTER_BITS'(1);
        end
    end

    // Combinational active-region / sync flags
    wire in_active_h = (hcounter >= HSYNC + HBACK) &&
                       (hcounter <  HSYNC + HBACK + HACTIVE);
    wire in_active_v = (vcounter >= VSYNC + VBACK) &&
                       (vcounter <  VSYNC + VBACK + VACTIVE);
    wire hsync_now   = (hcounter < HSYNC);
    wire vsync_now   = (vcounter < VSYNC);

    // Active-region coordinates (only valid when in_active_*)
    wire [HCOUNTER_BITS-1:0] h_active = hcounter - HCOUNTER_BITS'(HSYNC + HBACK);
    wire [VCOUNTER_BITS-1:0] v_active = vcounter - VCOUNTER_BITS'(VSYNC + VBACK);

    // Apply vertical centring margin: only render between V_MARGIN_TOP and
    // V_MARGIN_TOP + RENDER_HEIGHT. Above/below the console region just
    // emit BG even though video_de stays asserted.
    wire in_render_v = in_active_v &&
                       (v_active >= VCOUNTER_BITS'(V_MARGIN_TOP)) &&
                       (v_active <  VCOUNTER_BITS'(V_MARGIN_TOP + RENDER_HEIGHT));
    wire in_render   = in_active_h && in_render_v;

    // Render-coords (zero at top-left of the console area)
    wire [VCOUNTER_BITS-1:0] v_render = v_active - VCOUNTER_BITS'(V_MARGIN_TOP);

    // ------------------------------------------------------------------
    // Pipeline (3 cycles, h@N → video_data@N+3):
    //   cyc N:    cell coord & sync flags valid combinationally;
    //             char_ram read issued with combinational addr; glyph_x_1,
    //             glyph_y_1, hsync_1, vsync_1, de_1, render_1 capture them.
    //   cyc N+1:  char_ram_doutb valid; font_rom read issued with
    //             combinational addr {char_ram_doutb[6:0], glyph_y_1};
    //             glyph_x_2 / hsync_2 / vsync_2 / de_2 / render_2 capture
    //             the matching stage-1 values.
    //   cyc N+2:  font_rom_dout valid → pixel selection; output regs
    //             (video_data, video_de, video_hsync, video_vsync)
    //             capture at posedge N+3.
    //
    // Crucially the BRAM addresses are combinational (no extra input
    // register). Adding an input register skews the BRAM dout by one
    // cycle relative to the glyph_x pipeline and produces visibly
    // misaligned characters (we hit this on first silicon — every cell
    // showed pieces of two adjacent characters).
    // ------------------------------------------------------------------
    wire [4:0] char_row_now = v_render[9:5];      // 0..21
    wire [5:0] char_col_now = h_active[10:5];     // 0..39

    // Stage 0 → 1 pipeline regs
    logic [2:0] glyph_x_1, glyph_x_2;
    logic [2:0] glyph_y_1;
    logic       hsync_1, hsync_2;
    logic       vsync_1, vsync_2;
    logic       de_1,    de_2;
    logic       render_1, render_2;
    logic [7:0] attr_p1;        // attr_ram_doutb (cyc N+1) → align with font_rom_dout (cyc N+2)

    always_ff @(posedge pix_clk) begin
        glyph_x_1 <= h_active[4:2];
        glyph_y_1 <= v_render[4:2];
        hsync_1   <= hsync_now;
        vsync_1   <= vsync_now;
        de_1      <= in_active_h && in_active_v;
        render_1  <= in_render;

        glyph_x_2 <= glyph_x_1;
        hsync_2   <= hsync_1;
        vsync_2   <= vsync_1;
        de_2      <= de_1;
        render_2  <= render_1;

        // attr from cyc N+1 (= attr_ram_doutb) → consumed at cyc N+2.
        attr_p1   <= attr_ram_doutb;
    end

    // BRAM reads — combinational addr, registered dout (Gowin SDPB shape).
    always_ff @(posedge pix_clk) begin
        char_ram_doutb <= char_ram[{char_row_now, char_col_now}];
        attr_ram_doutb <= attr_ram[{char_row_now, char_col_now}];
        font_rom_dout  <= font_rom[{char_ram_doutb[6:0], glyph_y_1}];
    end

    // Stage 2 → output: font_rom_dout (← {char[h@N], v[N]}) and glyph_x_2
    // (← h@N[4:2]) are now both aligned with the same source cycle N.
    // attr_p1 is the attr byte from the same source cycle N.
    wire pixel_on = font_rom_dout[3'd7 - glyph_x_2];

    // 4-bit IRGB → 24-bit RGB. Each channel:
    //   intensity=0 →  bit=0:0x00,  bit=1:0xAA  (dark / mid)
    //   intensity=1 →  bit=0:0x55,  bit=1:0xFF  (gray-pedestal / full)
    function automatic logic [7:0] palette_channel(input logic intensity, input logic bit_set);
        case ({intensity, bit_set})
            2'b00:   palette_channel = 8'h00;
            2'b01:   palette_channel = 8'hAA;
            2'b10:   palette_channel = 8'h55;
            2'b11:   palette_channel = 8'hFF;
            default: palette_channel = 8'h00;
        endcase
    endfunction

    function automatic logic [23:0] palette_rgb(input logic [3:0] irgb);
        logic       i = irgb[3];
        logic [7:0] r = palette_channel(i, irgb[2]);
        logic [7:0] g = palette_channel(i, irgb[1]);
        logic [7:0] b = palette_channel(i, irgb[0]);
        palette_rgb = {r, g, b};
    endfunction

    wire [23:0] fg_color = palette_rgb(attr_p1[3:0]);
    wire [23:0] bg_color = palette_rgb(attr_p1[7:4]);

    always_ff @(posedge pix_clk) begin
        if (pix_rst) begin
            video_data  <= '0;
            video_de    <= 1'b0;
            video_hsync <= 1'b0;
            video_vsync <= 1'b0;
        end else begin
            video_de    <= de_2;
            video_hsync <= hsync_2;
            video_vsync <= vsync_2;
            video_data  <= render_2
                               ? (pixel_on ? fg_color : bg_color)
                               : 24'h000000;
        end
    end

    // Suppress unused-port warnings on cpu_rst (we don't reset the BSRAM —
    // it's expected to come up zeroed by FPGA configuration; software
    // should clear it if hot reset is desired).
    wire _unused = cpu_rst;

endmodule

`default_nettype wire
