#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare Pocket LCD and dedicated analog scanout at the PLL's real 2:1 ratio.

Run with the original /4 divider in its working startup phase. With --sweep
also check other starts against an independent x-coordinate schedule. With
--no-analog build both sides without INCLUDE_ANALOGIZER, as os20lite does, and
compare the LCD alone.
"""

import argparse
from pathlib import Path
import subprocess
import tempfile


def design(fpga, top):
    src = top.read_text()
    video = (fpga / 'common/video_CRT_scanout_indexed_BRAM.v').read_text()

    def extract(start, stop):
        i = src.index(start)
        return src[i:src.index(stop, i)]

    # One source file, two compile-time configurations. Extract the actual
    # Pocket reset, clock enable and fb_pixel_safe logic to catch top-level drift.
    s = '`timescale 1ns/1ps\n'
    for directive, module in [('undef', 'scan_ref'), ('define', 'scan_new')]:
        s += f'`{directive} POCKET_LCD_PHASE\n'
        s += video.replace('module video_CRT_scanout_indexed_BRAM', 'module ' + module, 1) + '\n'
    s += '''
    module compare (
    input wire legacy_ce,clk_core_49152,clk_vid,clk_vid_90deg,clk_sdram,reset_n,analog_fetch_ena,indexed,wide,
    input wire [1:0] analog_timing,
    output reg [31:0] lcd_count,ana_count,lb,ab,lp,ap,frames,
    output wire [31:0] diag
    );
    wire [23:0] framebuffer_pixel_color;
    reg [9:0] x_count,y_count;
    '''
    s += extract('    reg [1:0] reset_vid_sync;', '    wire            bcr_init_done_s;')
    s += extract('wire analog_ce_pix, analog_ce_half;', '// The generated source is progressive')
    s += extract('    reg         fbps_vid90_prev', '    // Palette write signals')
    s += '''
    wire [1:0] ref_ce;
    frac_cen #(.W(2)) pixel_ref(.clk(clk_core_49152),.n(10'd1),.m(10'd4),.cen(ref_ce));
    // For other startup phases, use the old x-count detector as an
    // independent oracle. The analog divider must fire at x=1,3,... .
    reg first_beat;
    always @(posedge clk_core_49152) first_beat<=!reset_n_analog;
    wire ce_B = analog_ce_pix;
`ifdef INCLUDE_ANALOGIZER
    wire ce_A = legacy_ce ? ref_ce[0] : (first_beat || (a.issue_lcd_read && x_count[0]));
    localparam ANALOG = 1;
`else
    wire ce_A = ce_B;
    localparam ANALOG = 0;
`endif
    '''
    s += extract('    reg line_start;', '    // Video scanout from SDRAM')
    s += '''
    always @(posedge clk_vid or negedge reset_n_vid)
        if (!reset_n_vid) begin x_count<=0; y_count<=0; end
        else if (x_count==779) begin
            x_count<=0; y_count<=y_count==524 ? 10'd0 : y_count+1'b1;
        end else x_count<=x_count+1'b1;
    wire [2:0] mode=indexed?3'd0:3'd3;
    wire [15:0] stride=indexed?16'd320:16'd640;
    reg [9:0] pal;
    always @(posedge clk_sdram or negedge reset_n) begin
       if (!reset_n) pal<=0;
       else if (pal < 270) pal<=pal+1'b1;
    end
    // Shared SDRAM model with 8..71 cycles of dispatch latency. Each pixel
    // varies with the halfword address. Compare both ports before responding.
    reg [10:0] remain;
    reg [6:0] stall;
    reg [24:0] address;
    wire [15:0] d = address[15:0] ^ {address[24:16],7'b0101010};
    wire [31:0] data = {d+16'd1,d};
    wire valid=(remain!=0 && stall==0);
    wire done=valid && remain==1;
    '''
    for name, module, pin in [('a', 'scan_ref', ''), ('b', 'scan_new', '.lcd_pixel_ce(lcd_pixel_ce),')]:
        s += f'''
    wire [23:0] {name}_pix,{name}_ana;
    wire [31:0] {name}_diag;
    wire [24:0] {name}_addr;
    wire [10:0] {name}_len;
    wire {name}_early,{name}_rd,{name}_bit,{name}_clk,{name}_hb,{name}_vb,{name}_hs,{name}_vs,{name}_busy;
    {module} #(.HAS_ANALOG_RASTER(ANALOG),.FETCH_CHUNK_WORDS(40),.LCD_H_READ_LEAD(10'd2)) {name} (
        {pin}
        .lcd_before_first_fetch({name}_early),.fetch_diag({name}_diag),
        .clk_video(clk_vid),.reset_n(reset_n_vid),
        .x_count(x_count),.y_count(y_count),.line_start(line_start),.pixel_color({name}_pix),
        .clk_analog(clk_core_49152),.reset_analog_n(reset_n_analog),.analog_ce_pix(ce_{name.upper()}),
        .analog_scanlines(2'd0),.analog_timing(analog_timing),.analog_fetch_ena(analog_fetch_ena),
        .analog_pixel_clk({name}_clk),.analog_pixel_color({name}_ana),.analog_hblank({name}_hb),
        .analog_vblank({name}_vb),.analog_hsync({name}_hs),.analog_vsync({name}_vs),
        .fb_base_addr(25'd0),.color_mode(mode),.fb_width(10'd320),.fb_height(10'd240),.fb_stride(stride),
        .out_width(wide?10'd640:10'd320),.out_height(wide?10'd480:10'd240),
        .analog_fb_base_addr(25'd320000),.analog_color_mode(mode),.analog_fb_width(10'd320),
        .analog_fb_height(10'd240),.analog_fb_stride(stride),.analog_out_height(analog_timing==1?10'd480:10'd240),
        .clk_palette(clk_sdram),.reset_palette_n(reset_n),.clk_sdram(clk_sdram),
        .burst_rd({name}_rd),.burst_addr({name}_addr),.burst_len({name}_len),.burst_32bit({name}_bit),
        .burst_data(data),.burst_data_valid(valid),.burst_data_done(done),
        .pal_wr(reset_n && pal<256),.pal_addr(pal[7:0]),.pal_data({{pal[7:0],~pal[7:0],pal[7:0]}}),
        .pal_commit(pal==260),.pal_busy({name}_busy)
    );
    '''
    s += '''
    assign diag=a_diag;
    assign framebuffer_pixel_color=b_pix;
    reg [23:0] fb_old=0;
    always @(posedge clk_core_49152)
        if (clk_vid_90deg && !fbps_vid90_prev) fb_old<=a_pix;
    always @(posedge clk_vid or negedge reset_n_vid)
       if (!reset_n_vid) frames<=0;
       else begin
          if (a_early!==b_early || fb_pixel_safe!==fb_old) $fatal(1,"LCD output mismatch at x%0d,y%0d",x_count,y_count);
          if (x_count==779 && y_count==524) frames<=frames+1;
       end
    reg [23:0] last_lp,last_ap;
    always @(posedge clk_core_49152 or negedge reset_n_analog) begin
        if (!reset_n_analog) begin
           lcd_count<=0; ana_count<=0; last_lp<=0; last_ap<=0;lp<=0; ap<=0;
        end else begin
           if (ce_A!==ce_B) $fatal(1,"analog strobe mismatch x%0d y%0d",x_count,y_count);
           if (a.issue_lcd_read!==b.issue_lcd_read)
               $fatal(1,"strobe mismatch x%0d,y%0d prev=%0d prev90=%b run=%b reset=%b",x_count,y_count,a.lcd_x_count_prev,fbps_vid90_prev,lcd_run,reset_n_vid);
           if ({a.issue_analog_read,a.issue_line_addr,a.issue_sub_pixel,a.issue_tag,a.read_tag_q1,a.analog_fetch_request,a.analog_fetch_src_latched} !==
               {b.issue_analog_read,b.issue_line_addr,b.issue_sub_pixel,b.issue_tag,b.read_tag_q1,b.analog_fetch_request,b.analog_fetch_src_latched})
                 $fatal(1,"read mismatch at x%0d,y%0d",x_count,y_count);
           if ({a_pix,a_ana,a_clk,a_hb,a_vb,a_hs,a_vs} !== {b_pix,b_ana,b_clk,b_hb,b_vb,b_hs,b_vs})
                 $fatal(1,"pixel mismatch at x%0d,y%0d",x_count,y_count);
           if (a.issue_lcd_read) lcd_count<=lcd_count+1;
           if (a.issue_analog_read) ana_count<=ana_count+1;
           if (a_pix!=last_lp) lp<=lp+1;
           if (a_ana!=last_ap) ap<=ap+1;
           last_lp<=a_pix;last_ap<=a_ana;
        end
    end
    always @(posedge clk_sdram or negedge reset_n) begin
        if (!reset_n) begin
            remain<=0;stall<=0;address<=0;lb<=0;ab<=0;
        end else begin
            if ({a_rd,a_addr,a_len,a_bit,a_diag,a_busy}!=={b_rd,b_addr,b_len,b_bit,b_diag,b_busy}) $fatal(1,"burst mismatch at x%0d,y%0d",x_count,y_count);
            if (a_rd) begin
                if (remain!=0 || a_len==0 || a_len>40 || !a_bit) $fatal(1,"invalid burst");
                remain<=a_len;address<=a_addr;stall<=7'd8+{1'b0,a_addr[10:5]};
                if (a_addr>=320000) ab<=ab+1; else lb<=lb+1;
            end else if (stall!=0) stall<=stall-1'b1;
            else if (valid) begin remain<=remain-1'b1; address<=address+25'd2; end
        end
    end
    endmodule
    '''
    return s


DRIVER = r"""
#include "Vcompare.h"
#include <cstdio>
#include <cstdlib>

static bool run_case(int phase, int mode, bool indexed) {
    Vcompare t;
    t.clk_vid = t.clk_core_49152 = t.clk_sdram = t.clk_vid_90deg = t.reset_n = 0;
    t.analog_fetch_ena = mode != 0;
    t.analog_timing = mode == 1 ? 0 : 1;
    t.indexed = indexed;
    t.wide = indexed || mode == 2;
    t.legacy_ce = phase == -1;
    t.eval();

    unsigned tick = t.legacy_ce ? 4 : phase;
    unsigned acc = 0;
    auto run = [&](unsigned ticks, bool release) {
        t.reset_n = release;
        // 196.608 MHz grid. Simultaneous edges must be evaluated together.
        for (unsigned i = 0; i < ticks; ++i, ++tick) {
            unsigned q = tick % 8;
            t.clk_core_49152 = (q % 4) < 2;
            t.clk_vid = q < 4;
            t.clk_vid_90deg = q >= 2 && q < 6;
            acc = (acc + 95000) % 196608;
            t.clk_sdram = acc < 98304;
            t.eval();
        }
    };
    if (t.legacy_ce) {
        run(152, false);  // old divider strobes at x=1
    } else {
        run(phase < 8 ? 80 : 88, false);
        // Release reset at every eighth of the video clock.
        for (int n = 0; n < 8; n++) {
            run(792 * 8, true);
            run(81, false);
        }
    }
    run(2 * 780 * 525 * 8 + 16384, true);  // palette visible in frame two
    printf("phase=%d mode=%s bpp=%d LCD and analog reads=%u,%u bursts=%u,%u changes=%u,%u\n",
           phase, mode == 0 ? "LCD" : mode == 1 ? "240p" : "480p", indexed ? 8 : 16,
           t.lcd_count, t.ana_count, t.lb, t.ab, t.lp, t.ap);
    fflush(stdout);
    const unsigned chunks = indexed ? 2 : 4;
    const unsigned lcd = chunks * (t.wide ? 480 : 240) * 2;
    const unsigned analog = mode ? chunks * (mode == 2 ? 480 : 240) * 2 : 0;
    const bool ok = t.frames == 2 && t.diag == 0 && t.lb == lcd && t.ab == analog &&
                    t.lcd_count >= 819000 && t.lp > 50000 &&
                    (!mode || (t.ana_count >= 409500 && t.ap > 50000));
    t.final();
    return ok;
}

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    const int count = atoi(argv[1]) ? 5 : 1;
    const int modes = atoi(argv[2]) ? 3 : 1;
    const int phases[] = {-1, 0, 4, 8, 12};
    for (int i = 0; i < count; ++i)
        for (int mode = 0; mode < modes; ++mode)
            for (int indexed = 0; indexed <= 1; ++indexed)
                if (!run_case(phases[i], mode, indexed)) {
                    fprintf(stderr, "FAIL scanout coverage or burst count\n");
                    return 1;
                }
    puts(modes == 3 ? "PASS Pocket LCD and analog differential scanout"
                    : "PASS Pocket LCD differential scanout without Analogizer");
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--fpga', type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument('--top', type=Path, help='override Pocket core_top.v')
    parser.add_argument('--verilator', default='verilator')
    parser.add_argument('--sweep', action='store_true', help='require phase-locked analog divider')
    parser.add_argument('--no-analog', action='store_true', help='build without INCLUDE_ANALOGIZER')
    args = parser.parse_args()
    defines = ['+define+POCKET_GUARD_FIRST_FETCH']
    if not args.no_analog:
        defines.append('+define+INCLUDE_ANALOGIZER')
    fpga = args.fpga.resolve()
    top = args.top or fpga / 'targets/pocket/core_top.v'
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        rtl, cpp = tmp / 'compare.v', tmp / 'compare.cpp'
        rtl.write_text(design(fpga, top))
        cpp.write_text(DRIVER)
        subprocess.run([args.verilator, '-Wno-fatal', '-Wno-BADVLTPRAGMA', '--cc', '--exe',
                        '--build', '-j', '2', '--top-module', 'compare', *defines, rtl, fpga / 'test/altsyncram_stub.v',
                        fpga / 'targets/pocket/frac_cen.v', cpp], cwd=tmp, check=True)
        subprocess.run([tmp / 'obj_dir/Vcompare', str(int(args.sweep)),
                        str(int(not args.no_analog))], cwd=tmp, check=True)


if __name__ == '__main__':
    main()
