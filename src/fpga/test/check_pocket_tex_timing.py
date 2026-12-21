#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare the two Pocket texture cache implementations cycle by cycle.

Run with python3 src/fpga/test/check_pocket_tex_timing.py and Verilator.
The os25 colormap uses 4-beat reads from a 16 KiB-aligned base while
texture reads use 16 beats. Both os20 ports share a single 4-beat store.
"""
from pathlib import Path
import subprocess
import tempfile

CACHE = Path(__file__).resolve().parents[1] / "common/gpu_tex_cache.v"
PROFILES = {"os20": (10, 4, 0, 0), "os25": (8, 6, 8, 1)}

BENCH = r"""`default_nettype none
module tb_tex #(
    parameter integer SET_BITS=10,
    parameter integer LINE_BITS=4,
    parameter integer CMAP_SET_BITS=0,
    parameter integer CMAP_REL_TAG=0
);
    localparam integer A_WORDS=1 << (LINE_BITS-2);
    localparam integer B_WORDS=CMAP_SET_BITS==0 ? A_WORDS : 4;
    bit [17:0] req_off_b;
    bit clk;
    bit reset_n, flush;
    bit req_valid, req_valid_b, req_wide, req_wide_b;
    bit [25:0] req_addr, req_addr_b;
    bit resp_pop_b, resp_flush_b;
    bit axi_arready, axi_rvalid, axi_rlast;
    bit [31:0] axi_rdata;

    // Compare every interface output on both sides of the clock edge.
    wire [76:0] x, y;
    wire [15:0] data0, data1, data0_b, data1_b;
    wire rdy0, rdy1, rdy0_b, rdy1_b, v0, v1, v0_b, v1_b;
    wire ar0, ar1;
    wire [31:0] aa0, aa1;
    wire [7:0] al0, al1;
    gpu_tex_reference #(.SET_BITS(SET_BITS), .LINE_BITS(LINE_BITS),
        .CMAP_SET_BITS(CMAP_SET_BITS), .CMAP_REL_TAG(CMAP_REL_TAG)) ref0(
        .req_ready(rdy0), .req_ready_b(rdy0_b),
        .resp_valid(v0), .resp_data(data0), .resp_valid_b(v0_b), .resp_data_b(data0_b),
        .axi_araddr(aa0), .axi_arvalid(ar0), .axi_arlen(al0), .*);
    gpu_tex_cache #(.SET_BITS(SET_BITS), .LINE_BITS(LINE_BITS),
        .CMAP_SET_BITS(CMAP_SET_BITS), .CMAP_REL_TAG(CMAP_REL_TAG)) dut(
        .req_ready(rdy1), .req_ready_b(rdy1_b),
        .resp_valid(v1), .resp_data(data1), .resp_valid_b(v1_b), .resp_data_b(data1_b),
        .axi_araddr(aa1), .axi_arvalid(ar1), .axi_arlen(al1), .*);
    assign x={rdy0,rdy0_b,v0,v0_b,data0,data0_b,ar0,aa0,al0};
    assign y={rdy1,rdy1_b,v1,v1_b,data1,data1_b,ar1,aa1,al1};

    int n;
    if (CMAP_SET_BITS!=0) begin : split_check
        always @(posedge clk) if (n>2) begin
            if ({ref0.g_cmap_store.b_data_write, ref0.g_cmap_store.b_tag_write}
               !=={dut.g_cmap_store.b_data_write, dut.g_cmap_store.b_tag_write})
                $fatal(1,"B write mismatch cycle=%0d",n);
            if (dut.g_cmap_store.b_tag_write && ref0.g_cmap_store.b_tag_waddr !== dut.g_cmap_store.b_tag_waddr)
                $fatal(1,"B tag mismatch cycle=%0d",n);
            if (dut.g_cmap_store.b_data_write &&
                {ref0.lat_set_b,ref0.fill_beat} !== {dut.lat_set_b,dut.fill_beat})
                $fatal(1,"B data mismatch cycle=%0d",n);
            if ((dut.g_cmap_store.b_data_write || dut.g_cmap_store.b_tag_write) &&
                (dut.read_en_a || dut.read_en_b)) $fatal(1,"split read/write overlap");
        end
    end
    // Idle addresses intentionally differ. An enabled access must
    // select the same slot in both versions, including fill primes.
    task automatic check;
        begin
            if (x!==y) $fatal(1,"output mismatch cycle=%0d ref=%h dut=%h",n,x,y);
            if ({ref0.state,ref0.read_en_a,ref0.read_en_b,ref0.tag_write,ref0.data_write}
              !=={dut.state,dut.read_en_a,dut.read_en_b,dut.tag_write,dut.data_write})
                $fatal(1,"FSM/enable mismatch cycle=%0d",n);
            if ((dut.read_en_a || dut.tag_write) && ref0.tag_address_a !== dut.tag_address_a)
                $fatal(1,"tag A mismatch cycle=%0d",n);
            if ((dut.read_en_a || dut.data_write) && ref0.data_address_a !== dut.data_address_a)
                $fatal(1,"data A mismatch cycle=%0d",n);
            if (dut.read_en_b && {ref0.read_set_b,ref0.read_word_b} !== {dut.read_set_b,dut.read_word_b})
                $fatal(1,"address B mismatch cycle=%0d",n);
            if ((dut.tag_write || dut.data_write) && (dut.read_en_a || dut.read_en_b))
                $fatal(1,"RAM conflict cycle=%0d",n);
        end
    endtask
    function automatic [25:0] address(input bit port_b);
        reg [25:0] raw;
        begin
            // Random conflicts intermixed with a small shared hot set
            // and separate hot sets to exercise simultaneous hits.
            raw=26'($urandom);
            case (raw[25:22])
                0: address=raw;
                1: address={1'b0,~raw[24],raw[23:20],12'b0,raw[7:0]};
                2,3: address={18'b0,raw[7:0]};
                default: address={17'b0,port_b,raw[7:0]};
            endcase
        end
    endfunction

    int left, seed, cycles, accept_a, accept_b, both, prime_a_count, prime_b_count;
    int replaced_a, replaced_b, double_full, held, fills, stalls, flush_midfill, soft_count, resets;
    int pair_run, longest, fills_a, fills_b, ar_stalls, accepted_flushes;
    bit [A_WORDS-1:0] targets_a;
    bit [B_WORDS-1:0] targets_b;
    bit sent_a, sent_b;
    initial begin
        seed=12345;
        void'($value$plusargs("seed=%d",seed));
        cycles=1000000;
        $display("SET_BITS=%0d seed=%0d cycles=%0d",SET_BITS,seed,cycles);
        void'($urandom(seed));
        for (n=0;n<cycles;n++) begin
            reset_n=n>2 && $urandom_range(59999)!=0;
            flush=reset_n && $urandom_range(16000)==0;
            resp_flush_b=reset_n && $urandom_range(2200)==0;
            resp_pop_b=reset_n && v0_b && (dut.state==dut.S_PIPE ? $urandom_range(7)!=0 : $urandom_range(31)==0);
            // Hold a pending request until accepted. Leave enough gaps
            // during fills to exercise the no-replacement path.
            if (sent_a || !req_valid || !reset_n) begin
                req_valid=reset_n && (dut.state==dut.S_PIPE ? $urandom_range(7)!=0 : $urandom_range(19)==0);
                req_wide=1'($urandom);
                req_addr=address(0);
            end
            if (sent_b || !req_valid_b || !reset_n) begin
                req_valid_b=reset_n && (dut.state==dut.S_PIPE ? $urandom_range(7)!=0 : $urandom_range(19)==0);
                req_wide_b=1'($urandom);
                req_addr_b=address(1);
                req_off_b=req_addr_b[17:0];
                if (CMAP_REL_TAG!=0) req_addr_b=26'h1254000+{8'd0,req_off_b};
            end
            axi_arready=reset_n && left==0 && $urandom_range(3)!=0;
            axi_rvalid=reset_n && left>0 && $urandom_range(2)!=0;
            axi_rlast=axi_rvalid && left==1;
            axi_rdata=$urandom;
            #1;
            if(n>2) check();
            sent_a=req_valid && rdy0;
            sent_b=req_valid_b && rdy0_b;
            if(!reset_n) begin left=0; resets++; end
            else begin
                if (sent_a) accept_a++;
                if (sent_b) accept_b++;
                if (sent_a && sent_b && dut.pipe_hit_a && dut.pipe_hit_b) begin
                    pair_run++;
                    both++;
                    if(pair_run>longest) longest=pair_run;
                end else pair_run=0;
                if (ar0 && axi_arready) begin
                    left=dut.lat_port ? B_WORDS : A_WORDS;
                    if ({24'd0,al0}!=left-1 || (aa0 & (left*4-1))!=0)
                        $fatal(1,"AXI length/alignment error");
                    fills++;
                    if (dut.lat_port) begin
                        fills_b++;
                        targets_b[dut.lat_word_b]=1;
                    end else begin
                        fills_a++;
                        targets_a[dut.lat_word]=1;
                    end
                end
                if (ar0 && !axi_arready) ar_stalls++;
                if (flush && (rdy0 || rdy0_b)) accepted_flushes++;
                if (axi_rvalid) left--;
                if (left!=0 && !axi_rvalid) stalls++;
                if (dut.state==dut.S_FILL_OUT && !dut.flush_block) begin
                    if (!dut.lat_port) begin
                        if (sent_a) replaced_a++;
                        else prime_a_count++;
                    end else begin
                        if (sent_b) replaced_b++;
                        else prime_b_count++;
                        if (req_valid_b && dut.pipe_b_live && dut.held_valid_b) double_full++;
                    end
                end
                if (dut.held_valid_b) held++;
                if (resp_flush_b) soft_count++;
                if (flush && dut.state==dut.S_FILL_DATA) flush_midfill++;
            end
            clk=1;
            #1;
            if (n>2) check();
            clk=0;
            #1;
        end
        $display("accept_a=%0d accept_b=%0d dual_hit_accepts=%0d longest_dual_hit_run=%0d fills=%0d gaps=%0d",accept_a,accept_b,both,longest,fills,stalls);
        $display("fill_prime_a=%0d fill_replace_a=%0d fill_prime_b=%0d fill_replace_b=%0d fill_b_both_full=%0d held=%0d",prime_a_count,replaced_a,prime_b_count,replaced_b,double_full,held);
        $display("flush_midfill=%0d resp_flush_b=%0d reset=%0d",flush_midfill,soft_count,resets);
        $display("fills_a=%0d fills_b=%0d ar_stalls=%0d targets_a=%h targets_b=%h",fills_a,fills_b,ar_stalls,targets_a,targets_b);
        if (!(&targets_a) || !(&targets_b) || ar_stalls==0 || accepted_flushes!=0) $fatal(1,"target coverage");
        if (accept_a<500 || accept_b<500 || both<250 || longest<2 || fills<500 || stalls<100 ||
            prime_a_count<10 || prime_b_count<10 || replaced_a<20 || replaced_b<20 ||
            double_full==0 || held<50 || flush_midfill==0 || soft_count==0 || resets<4) $fatal(1,"coverage");
        $display("PASS");
        $finish;
    end
endmodule
"""


def preprocess(*options):
    return subprocess.check_output(["verilator", "-E", "-P", *options, CACHE], text=True)


def main():
    stock = preprocess()
    timing = preprocess("-DPOCKET_TEX_TIMING")
    if stock == timing or stock.count("module gpu_tex_cache #(") != 1:
        raise RuntimeError("Expected distinct stock and timing implementations")
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        ref = stock.replace("module gpu_tex_cache #(", "module gpu_tex_reference #(")
        (work / "gpu_tex_reference.v").write_text(ref)
        (work / "gpu_tex_cache.v").write_text(timing)
        (work / "tb_tex.sv").write_text(BENCH)
        for name, (sets, line, cmap, relative) in PROFILES.items():
            print(f"Testing {name}", flush=True)
            subprocess.run([
                "verilator", "--binary", "--timing", "--assert", "-j", "2",
                "-Wno-fatal", "--Mdir", name, "--top-module", "tb_tex",
                f"-GSET_BITS={sets}", f"-GLINE_BITS={line}",
                f"-GCMAP_SET_BITS={cmap}", f"-GCMAP_REL_TAG={relative}",
                "tb_tex.sv", "gpu_tex_reference.v", "gpu_tex_cache.v",
            ], cwd=work, check=True)
            for seed in (751, 28009):
                subprocess.run([work / name / "Vtb_tex", f"+seed={seed}"],
                               cwd=work, check=True)


if __name__ == "__main__":
    main()
