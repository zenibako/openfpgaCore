// SPDX-License-Identifier: Apache-2.0
// Pocket LCD swap test. Connect the real swap controller and scanout.
// Only the burst responder is synthetic. Pixel data is irrelevant here.
module tb_os30_swap (
    input wire clk, vid, rst_n, swap, init_aw, init_w,
    input wire [9:0] width, height, x_count, y_count,
    input wire vsync, line_start, indexed,
    output wire has_analog,
    output wire [24:0] addr, base,
    output wire rd, pending, awready, wready,
    output wire [10:0] len
);
    localparam ANALOG = `ifdef INCLUDE_ANALOGIZER 1 `else 0 `endif;
    assign has_analog = (ANALOG != 0);
    wire before_fetch;
    axi_periph_slave #(
        .CLK_HZ(95000000), .INCLUDE_ANALOGIZER(ANALOG), .INCLUDE_LINK(0)
    ) bus (
        .clk(clk), .reset_n(rst_n), .vsync(vsync), .early_vblank(before_fetch),
        .os_inmenu(1'b0), .gpu_swap_req(swap), .gpu_swap_idx(2'd1),
        .fb_display_addr(base), .fb_swap_pending_o(pending),
        .s_axi_awvalid(init_aw), .s_axi_awaddr(32'h4000000c), .s_axi_awlen(8'd0),
        .s_axi_awburst(2'd1), .s_axi_awready(awready),
        .s_axi_wvalid(init_w), .s_axi_wdata(32'd0), .s_axi_wstrb(4'hf), .s_axi_wlast(1'b1),
        .s_axi_wready(wready), .s_axi_arvalid(1'b0), .s_axi_bready(1'b1), .s_axi_rready(1'b1)
    );

    reg [10:0] words;
    always @(posedge clk) begin
        if (!rst_n) words <= 0;
        else if (rd) words <= len;
        else if (words != 0) words <= words - 1'b1;
    end

    video_CRT_scanout_indexed_BRAM #(
        .HAS_ANALOG_RASTER(ANALOG), .FETCH_CHUNK_WORDS(40), .LCD_H_READ_LEAD(10'd2)
    ) video (
        .lcd_before_first_fetch(before_fetch),
`ifdef POCKET_LCD_PHASE
        // This address-only bench drives one analog tick per video tick.
        .lcd_pixel_ce(1'b1),
`endif
        .clk_video(vid), .clk_sdram(clk), .clk_palette(clk), .clk_analog(vid),
        .reset_n(rst_n), .reset_palette_n(rst_n), .reset_analog_n(rst_n),
        .line_start(line_start), .x_count(x_count), .y_count(y_count),
        .out_height(height), .out_width(width), .fb_width(width), .fb_height(height),
        .fb_stride(indexed ? {6'd0, width} : {5'd0, width, 1'b0}),
        .color_mode(indexed ? 3'd0 : 3'd3), .fb_base_addr(base),
        .analog_fetch_ena(1'b0), .burst_rd(rd), .burst_len(len), .burst_addr(addr),
        .burst_data(32'd0), .burst_data_valid(words != 0), .burst_data_done(words == 1)
    );
endmodule
