#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check OS25 timing edits against the actual generated forwarding, RVC and GShare logic."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def extract(source, module):
    # Collect the combinational assignments between the listed inputs and
    # outputs. This includes the original PC arbiter, BTB masks and history
    # priority, which are upstream of the hash in the generated netlist.
    source = source.split("\nendmodule", 1)[0]
    inputs = {
        "lane0_integer_WriteBackPlugin_logic_stages_0_hits": "stim[1:0]",
        "lane0_IntFormatPlugin_logic_stages_0_hits": "stim[3:2]",
        "_zz_execute_ctrl1_down_integer_RS1_lane0": "stim[7:4]",
        "_zz_execute_ctrl1_down_integer_RS2_lane0": "~stim[7:4]",
        "when_ExecuteLanePlugin_l196": "stim[8]",
        "when_ExecuteLanePlugin_l196_1": "~stim[8]",
        "TrapPlugin_logic_harts_0_trap_pcPort_valid": "ctrl[0]",
        "HistoryPlugin_logic_onFetch_ports_2_valid": "ctrl[1]",
        "early0_BranchPlugin_logic_jumpLogic_doIt": "ctrl[2]",
        "fetch_logic_ctrls_1_up_isValid": "ctrl[3]",
        "BtbPlugin_logic_applyIt_correctionSent": "ctrl[4]",
        "fetch_logic_ctrls_1_down_BtbPlugin_logic_chunksLogic_0_hitCalc_HIT": "ctrl[5]",
        "fetch_logic_ctrls_1_down_BtbPlugin_logic_chunksLogic_0_predict_TAKEN": "ctrl[6]",
        "fetch_logic_ctrls_1_down_BtbPlugin_logic_chunksLogic_0_readRsp_ENTRY_isBranch": "ctrl[7]",
        "TrapPlugin_logic_harts_0_trap_pcPort_payload_pc": "payload[31:0]",
        "early0_BranchPlugin_logic_pcPort_payload_pc": "payload[63:32]",
        "BtbPlugin_logic_pcPort_payload_pc": "payload[95:64]",
        "PcPlugin_logic_harts_0_self_flow_payload_pc": "payload[127:96]",
        "HistoryPlugin_logic_onFetch_ports_2_payload_history": "payload[139:128]",
        "HistoryPlugin_logic_onFetch_ports_1_payload_history": "payload[151:140]",
        "HistoryPlugin_logic_onFetch_value": "payload[163:152]",
        "fetch_logic_ctrls_1_down_Prediction_BRANCH_HISTORY": "payload[175:164]",
    }
    for i, name in enumerate([
        "early0_BranchPlugin_logic_wb_payload",
        "early0_IntAluPlugin_logic_wb_payload",
        "early0_BarrelShifterPlugin_logic_wb_payload",
        "execute_ctrl3_down_lane0_integer_WriteBackPlugin_logic_DATA_lane0",
        "execute_ctrl4_up_lane0_integer_WriteBackPlugin_logic_DATA_lane0",
        "execute_ctrl5_down_lane0_integer_WriteBackPlugin_logic_DATA_lane0",
        "execute_lane0_bypasser_integer_RS1_port_data",
        "lane0_integer_WriteBackPlugin_logic_stages_2_muxed",
    ]):
        mask = (0x9e3779b9 * (i + 1)) & 0xffffffff
        inputs[name] = f"{{32{{stim[{i + 9}]}}}} ^ 32'h{mask:08x}"

    inputs["_zz_AlignerPlugin_logic_extractors_0_ctx_instruction"] = "sel"
    for i in range(4):
        inputs[f"AlignerPlugin_logic_slices_data_{i}"] = f"slices[{16*i+15}:{16*i}]"

    # Complement RS2 to catch accidental cross-port wiring.
    inputs["execute_lane0_bypasser_integer_RS2_port_data"] = (
        "~(" + inputs["execute_lane0_bypasser_integer_RS1_port_data"] + ")"
    )

    declarations = {}
    declaration = (r"^  (?:\(\*[^\n]*?\*\) )?((?:wire|reg)\s+(?:\[\d+:\d+\]\s+)?(\w+))"
                   r"(?: /\*.*?\*/ )?;")
    for line in re.finditer(declaration, source, re.M):
        declarations[line[2]] = "  " + line[1] + ";"
    drivers = {}
    for pattern in [
        r"^  assign (\w+) =\s+[^;]+;",
        r"^  always @\(\*\) begin\n    (\w+)(?:\[\d+\])? =\s+.*?^  end$",
        r"^  (?:\(\* keep \*\) )?wire (?:\[\d+:\d+\] )?(os25_\w+) =\s+[^;]+;",
    ]:
        for match in re.finditer(pattern, source, re.M | re.S):
            drivers[match[1]] = match[0]
    # Two RVC helper muxes open with a case rather than a default assignment.
    for match in re.finditer(r"^  always @\(\*\) begin\n    case\([^\n]+\)\n"
                             r"      [^\n]+? : (\w+) = .*?^  end$", source, re.M | re.S):
        drivers[match[1]] = match[0]
    code = [f"module {module}(input wire [16:0] stim, input wire [7:0] ctrl, "
            "input wire [175:0] payload, input wire [63:0] slices, input wire [3:0] sel, "
            "output wire [95:0] forwarded, output wire [10:0] hash, output wire [34:0] rvc);"]
    used = set()

    def add(name):
        if name in used:
            return
        used.add(name)
        if name in inputs:
            code.append(declarations[name].replace("reg ", "wire ")[:-1] + " = " + inputs[name] + ";")
            return
        body = drivers[name]
        for dep in re.findall(r"\b\w+\b", body):
            if dep in declarations or dep in drivers:
                add(dep)
        if name in declarations:
            code.append(declarations[name])
        code.append(body)

    results = ["lane0_integer_WriteBackPlugin_logic_stages_0_muxed",
               "execute_ctrl1_down_integer_RS1_lane0", "execute_ctrl1_down_integer_RS2_lane0"]
    for name in results + ["fetch_logic_ctrls_0_down_GSharePlugin_logic_HASH"]:
        add(name)
    add("decode_ctrls_0_up_Decode_INSTRUCTION_0")
    add("decode_ctrls_0_up_Decode_DECOMPRESSION_FAULT_0")
    raw = "AlignerPlugin_logic_extractors_0_ctx_instruction"
    if module == "stock":
        flags = f"~|{raw}[11:7], ~|{raw}[6:2]"
    else:
        flags = "os25_rvc_rd_zero, os25_rvc_rs2_zero"
        add("os25_rvc_rd_zero")
        add("os25_rvc_rs2_zero")
    code.append("  assign rvc = {" + flags + ", decode_ctrls_0_up_Decode_DECOMPRESSION_FAULT_0, "
                "decode_ctrls_0_up_Decode_INSTRUCTION_0};")
    code.append("  assign forwarded = {" + ", ".join(results) + "};")
    code.append("  assign hash = fetch_logic_ctrls_0_down_GSharePlugin_logic_HASH;\nendmodule\n")
    return "\n".join(code)


def main(verilator, base, candidate):
    design = extract(Path(base).read_text(), "stock") + extract(Path(candidate).read_text(), "optimized")
    design += """
module top;
  reg [16:0] stim;
  reg [7:0] ctrl;
  reg [175:0] payload;
  reg [63:0] slices;
  reg [3:0] sel;
  wire [34:0] old_rvc, new_rvc;
  wire [95:0] expected, actual;
  wire [10:0] old_hash, new_hash;
  stock a(stim, ctrl, payload, slices, sel, expected, old_hash, old_rvc);
  optimized b(stim, ctrl, payload, slices, sel, actual, new_hash, new_rvc);
  initial begin
    // The forwarding functions operate bitwise. Cover every combination
    // of 9 enables and 8 payload inputs for each operand, including overlaps.
    for (integer i = 0; i < 131072; i++) begin
      stim = i[16:0];
      #1;
      if (expected !== actual)
        $fatal(1, "stim=%h expected=%h actual=%h", stim, expected, actual);
    end
    $display("PASS 131072 writeback and forwarding combinations");
    // Each fixed control vector gives an affine function of the PC and
    // history bits. Check zero and the complete basis, including trap overrides.
    for (integer c = 0; c < 256; c++) begin
      ctrl = c[7:0];
      for (integer k = 0; k <= 176; k++) begin
        payload = 176'd1 << k;
        #1;
        if (old_hash !== new_hash)
          $fatal(1, "GShare ctrl=%h bit=%d expected=%h actual=%h", ctrl, k, old_hash, new_hash);
      end
    end
    $display("PASS 256 GShare controls x 177 payload vectors");
    // Every possible 16-bit encoding at every slice position.
    for (integer i=0; i<65536; i++) begin
      slices = {4{i[15:0]}} ^ 64'h5a05_cccc_f0f0_0000;
      for (integer n=0; n<4; n++) begin
        sel = 4'd1 << n;
        #1;
        if (old_rvc !== new_rvc)
          $fatal(1, "RVC sel=%h slices=%h expected=%h actual=%h", sel, slices, old_rvc, new_rvc);
      end
    end
    $display("PASS 65536 RVC encodings at each of four positions");
    // For each field independently, sweep all four 5-bit values and
    // all selector masks. This includes empty and overlapping selects.
    for (integer i=0; i<1048576; i++) begin
      for (integer n=0; n<4; n++) begin
        slices[16*n +: 16] = {4'h8, i[5*n +: 5], ~i[5*n +: 5], 2'b10};
      end
      for (integer m=0; m<16; m++) begin
        sel = m[3:0];
        #1;
        if (old_rvc !== new_rvc)
          $fatal(1, "RVC sel=%h slices=%h expected=%h actual=%h", sel, slices, old_rvc, new_rvc);
      end
    end
    $display("PASS 16777216 RVC field and select combinations");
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
