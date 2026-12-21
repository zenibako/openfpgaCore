#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare the actual combinational C1A and optimized CPU timing changes."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def extract(source, module):
    # The three results are bitwise and neither operand depends on the other.
    # Exercise all 9 control and 8 data inputs for each bit of each operand.
    # Complement the second port's stimulus so accidental aliasing is visible.
    code = [f"module {module}(input wire [16:0] in, output wire [95:0] observed);", """
  wire [1:0] lane0_integer_WriteBackPlugin_logic_stages_0_hits = in[1:0];
  wire [1:0] lane0_IntFormatPlugin_logic_stages_0_hits = in[3:2];
  wire [3:0] _zz_execute_ctrl1_down_integer_RS1_lane0 = in[7:4];
  wire [3:0] _zz_execute_ctrl1_down_integer_RS2_lane0 = ~in[7:4];
  wire when_ExecuteLanePlugin_l196 = in[8];
  wire when_ExecuteLanePlugin_l196_1 = ~in[8];
  reg [31:0] _zz_execute_ctrl1_down_integer_RS1_lane0_1;
  reg [31:0] _zz_execute_ctrl1_down_integer_RS2_lane0_1;
"""]
    values = [
        "early0_BranchPlugin_logic_wb_payload",
        "early0_IntAluPlugin_logic_wb_payload",
        "early0_BarrelShifterPlugin_logic_wb_payload",
        "execute_ctrl3_down_lane0_integer_WriteBackPlugin_logic_DATA_lane0",
        "execute_ctrl4_up_lane0_integer_WriteBackPlugin_logic_DATA_lane0",
        "execute_ctrl5_down_lane0_integer_WriteBackPlugin_logic_DATA_lane0",
        "execute_lane0_bypasser_integer_RS1_port_data",
        "lane0_integer_WriteBackPlugin_logic_stages_2_muxed",
    ]
    for i, name in enumerate(values):
        mask = (0x9e3779b9 * (i + 1)) & 0xffffffff
        code.append(f"  wire [31:0] {name} = {{32{{in[{i+9}]}}}} ^ 32'h{mask:08x};")
    code.append("  wire [31:0] execute_lane0_bypasser_integer_RS2_port_data = "
                "~execute_lane0_bypasser_integer_RS1_port_data;")
    code.extend(re.findall(r"^  \(\* keep \*\) wire os30_wb0_\w+ = [^;]+;", source, re.M))
    for name in [
        "lane0_IntFormatPlugin_logic_stages_0_raw",
        "lane0_IntFormatPlugin_logic_stages_0_wb_payload",
        "lane0_integer_WriteBackPlugin_logic_stages_0_muxed",
        "execute_ctrl2_lane0_integer_WriteBackPlugin_logic_DATA_lane0_bypass",
        "execute_ctrl2_down_lane0_integer_WriteBackPlugin_logic_DATA_lane0",
    ]:
        assignment, = re.findall(r"^  assign " + name + r" =\s+[^;]+;", source, re.M)
        code.extend([f"  wire [31:0] {name};", assignment])
    for i in (1, 2):
        start = source.index(f"  (* keep *) wire [31:0] os30_integer_rs{i}_")
        stop = source.index(f"  assign execute_ctrl1_down_integer_RS{i}_lane0 =", start)
        code.append(source[start:stop])
    code.append("""  assign observed = {lane0_integer_WriteBackPlugin_logic_stages_0_muxed,
      _zz_execute_ctrl1_down_integer_RS1_lane0_1, _zz_execute_ctrl1_down_integer_RS2_lane0_1};
endmodule
""")
    return "\n".join(code)


def extract_hash(source, module):
    # Check the branch history and PC valids from the actual netlist.
    code = [f"module {module}(input wire [5:0] ctrl, input wire [175:0] payload, output wire [12:0] observed);", """
  wire TrapPlugin_logic_harts_0_trap_pcPort_valid = ctrl[0];
  wire HistoryPlugin_logic_onFetch_ports_2_valid = ctrl[1];
  wire early0_BranchPlugin_logic_jumpLogic_doIt = ctrl[2];
  wire HistoryPlugin_logic_onFetch_ports_0_valid = ctrl[3];
  wire fetch_logic_ctrls_1_down_BtbPlugin_logic_chunksLogic_0_predict_TAKEN = ctrl[4];
  wire fetch_logic_ctrls_1_down_BtbPlugin_logic_chunksLogic_0_readRsp_ENTRY_isBranch = ctrl[5];
  wire [31:0] TrapPlugin_logic_harts_0_trap_pcPort_payload_pc = payload[31:0];
  wire [31:0] early0_BranchPlugin_logic_pcPort_payload_pc = payload[63:32];
  wire [31:0] BtbPlugin_logic_pcPort_payload_pc = payload[95:64];
  wire [31:0] PcPlugin_logic_harts_0_self_flow_payload_pc = payload[127:96];
  wire [11:0] HistoryPlugin_logic_onFetch_ports_2_payload_history = payload[139:128];
  wire [11:0] HistoryPlugin_logic_onFetch_ports_1_payload_history = payload[151:140];
  wire [11:0] HistoryPlugin_logic_onFetch_value = payload[163:152];
  wire [11:0] fetch_logic_ctrls_1_down_Prediction_BRANCH_HISTORY = payload[175:164];
  wire [12:0] fetch_logic_ctrls_0_down_GSharePlugin_logic_HASH;
"""]
    for name in ("early0_BranchPlugin_logic_pcPort_valid", "early0_BranchPlugin_logic_historyPort_valid",
                 "HistoryPlugin_logic_onFetch_ports_1_valid"):
        assignment, = re.findall(r"^  assign " + name + r" = [^;]+;", source, re.M)
        code.extend([f"  wire {name};", assignment])
    start = source.index("  wire [31:0] os30_gshare_pc_")
    end = source.index("  assign fetch_logic_ctrls_0_down_GSharePlugin_logic_BYPASS_valid =", start)
    code.extend([source[start:end], "  assign observed = fetch_logic_ctrls_0_down_GSharePlugin_logic_HASH;\nendmodule\n"])
    return "\n".join(code)


def extract_enables(source, module):
    inputs = ["fetch_logic_ctrls_2_up_valid", "fetch_logic_ctrls_3_down_valid", "fetch_ready_allow",
              "fetch_ready_empty", "os30_decode2_ready_free", "os30_decode2_ready_allow", "when_CtrlLink_l191_1"]
    inputs.extend(f"DispatchPlugin_logic_rsHazardChecker_0_onLl_0_onRs_{i}_hazard" for i in range(3))
    code = [f"module {module}(input wire [9:0] in, output wire [3:0] observed);"]
    code.extend(f"  wire {name} = in[{i}];" for i, name in enumerate(inputs))
    start = source.find("  (* keep *) wire os30_fetch_ram_free")
    if start >= 0:
        code.append(source[start:source.index("  always @(posedge clk)", start)])
    for name in ("decode_ctrls_2_down_ready", "fetch_logic_ctrls_1_up_ready"):
        block, = re.findall(r"^  always @\(\*\) begin\n    " + name + r" = .*?^  end\n", source, re.M | re.S)
        code.extend([f"  reg {name};", block])
    wires = ["fetch_logic_ctrls_3_down_ready", "fetch_logic_ctrls_3_down_isReady", "fetch_logic_ctrls_3_up_ready",
             "fetch_logic_ctrls_2_down_ready", "fetch_logic_ctrls_2_down_isReady", "fetch_logic_ctrls_2_up_ready",
             "fetch_logic_ctrls_1_down_ready", "fetch_logic_ctrls_1_down_isReady", "fetch_logic_ctrls_0_down_ready",
             "fetch_logic_ctrls_0_down_isReady", "FetchL1Plugin_logic_cmd_doIt", "BtbPlugin_logic_memRead_cmd_valid",
             "BtbPlugin_logic_ras_readIt"]
    for name in wires:
        assignment, = re.findall(r"^  assign " + name + r" = [^;]+;", source, re.M)
        code.extend([f"  wire {name};", assignment])
    gshare, = re.findall(r"if\((\w+)\) begin\n      GSharePlugin_logic_mem_banks_0_spinal_port1 <=", source)
    code.append("  assign observed = {FetchL1Plugin_logic_cmd_doIt, BtbPlugin_logic_memRead_cmd_valid, "
                "BtbPlugin_logic_ras_readIt, " + gshare + "};\nendmodule\n")
    return "\n".join(code)


def main(verilator, base, optimized):
    old, new = Path(base).read_text(), Path(optimized).read_text()
    design = extract(old, "original") + extract(new, "optimized")
    design += extract_hash(old, "oldhash") + extract_hash(new, "newhash")
    design += extract_enables(old, "oldenable") + extract_enables(new, "newenable")
    design += """
module top;
  reg [16:0] stim;
  wire [95:0] expected, actual;
  original a(stim, expected);
  optimized b(stim, actual);
  reg [5:0] ctrl;
  reg [175:0] payload;
  wire [12:0] hash_a, hash_b;
  oldhash c(ctrl, payload, hash_a);
  newhash d(ctrl, payload, hash_b);
  wire [3:0] enable_a, enable_b;
  oldenable e(stim[9:0], enable_a);
  newenable f(stim[9:0], enable_b);
  initial begin
    for (integer i = 0; i < 131072; i++) begin
      stim = i[16:0];
      #1;
      if (expected !== actual)
        $fatal(1, "stim=%h expected=%h actual=%h", stim, expected, actual);
    end
    $display("PASS 131072 combinations of writeback and operand forwarding inputs");
    for (integer i = 0; i < 1024; i++) begin
      stim = i[16:0];
      #1;
      if (enable_a !== enable_b) $fatal(1, "Read enable mismatch at %h", stim);
    end
    $display("PASS 1024 combinations of fetch, BTB, RAS and GShare enables");
    // For each control vector the hash is affine over the payload bits.
    // Check every basis vector plus zero, including independent trap valids.
    for (integer i = 0; i < 64; i++) begin
      ctrl = i[5:0];
      for (integer bitno = 0; bitno <= 176; bitno++) begin
        payload = 176'd1 << bitno;
        #1;
        if (hash_a !== hash_b) $fatal(1, "GShare mismatch ctrl=%h bit=%d", ctrl, bitno);
      end
    end
    $display("PASS 64 GShare controls x 177 payload vectors");
    $finish;
  end
endmodule
"""
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "compare.sv"
        path.write_text(design)
        subprocess.run([verilator, "--binary", "--timing", "--top-module", "top", path],
                       cwd=tmp, check=True)
        subprocess.run([Path(tmp) / "obj_dir/Vtop"], cwd=tmp, check=True)


if __name__ == "__main__":
    main(*sys.argv[1:])
