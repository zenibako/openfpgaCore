#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check the pinned OS20 timing patch and the changed combinational RTL.

Use a regenerated OS20 netlist (make -C src/fpga/targets/pocket cpu VARIANT=os20).
    python3 src/fpga/test/check_os20_timing.py [--cpu path/to/VexiiRiscv_os20.v]
    python3 src/fpga/test/check_os20_timing.py verilator STOCK.v CANDIDATE.v
Requires GNU patch, Verilator with --binary, Make and a C++ compiler.
No firmware, Quartus or game data required.
"""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import tempfile

VENDOR = Path(__file__).resolve().parents[1] / 'vendor/vexriscv'
BASE = VENDOR / 'VexiiRiscv/VexiiRiscv_os20.v'
PATCH = VENDOR / 'os20-timing.patch'
OLD = 'f392060fabe8531dc94bc79e1c94ea204fa7f9a16cbeda42b269497d0b3ce9ad'
NEW = '0db2d36e6ed905c5618ee9d42ad86efd1175e1e56c75bd0eb363ed529222fe6d'


class Cone:
    """Extract the real generated drivers between named cut points."""
    def __init__(self, text):
        text = text.split('\nendmodule', 1)[0]
        self.decls = {}
        self.drivers = {}
        for kind, width, name in re.findall(
                r'^  (wire|reg)\s+(\[\d+:0\])?\s*(\w+);', text, re.M):
            self.decls[name] = (kind, width)
        for width, name, rhs in re.findall(
                r'^  (?:\(\* keep \*\) )?wire\s+(\[\d+:0\])?\s*(os20_\w+) =([^;]+);', text, re.M):
            self.decls[name] = ('wire', width)
            self.drivers[name] = [f'  assign {name} ={rhs};']
        for m in re.finditer(
                r'^  assign \w+\s*=.*?;|^  always @\(\*\) begin\n.*?^  end\n', text, re.M | re.S):
            lhs = set(re.findall(r'\b(\w+)\s*(?:\[[^;\n]*?\])?\s*=(?!=)', m[0]))
            for name in lhs & self.decls.keys():
                self.drivers.setdefault(name, []).append(m[0])

    def module(self, name, bindings, outputs, ports, width):
        todo = list(outputs)
        declared = set()
        statements = set()
        while todo:
            net = todo.pop()
            if net in declared:
                continue
            declared.add(net)
            if net in bindings:
                continue
            drivers = self.drivers.get(net, [])
            if len(drivers) != 1:
                raise ValueError(f'{net} has {len(drivers)} drivers in the extracted cone')
            statements.add(drivers[0])
            todo.extend(set(re.findall(r'\b\w+\b', drivers[0])) & self.decls.keys())
        unused = set(bindings) - declared
        if unused:
            raise ValueError(f'{name} missed input signals {sorted(unused)}')
        result = [f'module {name}({ports}, output wire [{width-1}:0] observed);']
        for net in sorted(declared):
            kind, bits = self.decls[net]
            if net in bindings:
                result.append(f'  wire {bits} {net} = {bindings[net]};')
            else:
                result.append(f'  {kind} {bits} {net};')
        result.extend(sorted(statements))
        result.append('  assign observed = {' + ','.join(outputs) + '};\nendmodule\n')
        return '\n'.join(result)


def word(bit, index):
    # The cones are bitwise. Complement selected bit positions so each
    # position still sees the full truth table, with distinct lane patterns.
    mask = (0x9e3779b9 * (index + 1)) & 0xffffffff
    return f"{{32{{stim[{bit}]}}}} ^ 32'h{mask:08x}"


def writeback(cone, name):
    inputs, outputs = {}, []
    for lane in (0, 1):
        base = 7 * lane
        inputs[f'execute_ctrl2_up_LANE_SEL_lane{lane}'] = f'stim[{base}]'
        for i, kind in enumerate(('IntAlu', 'BarrelShifter', 'Branch')):
            prefix = f'early{lane}_{kind}Plugin_logic_wb'
            inputs[prefix + '_valid'] = f'stim[{base + i + 1}]'
            inputs[prefix + '_payload'] = word(base + i + 4, lane * 3 + i)
        outputs.append(f'lane{lane}_integer_WriteBackPlugin_logic_stages_0_muxed')
    return cone.module(name, inputs, outputs, 'input wire [13:0] stim', 64)


def forwarding(cone, name):
    inputs, outputs = {}, []
    for stage in (2, 3, 4, 5):
        for lane in (0, 1):
            signal = f'execute_ctrl{stage}_down_lane{lane}_integer_WriteBackPlugin_logic_DATA_lane{lane}'
            bit = 2 * (stage - 2) + lane
            inputs[signal] = word(bit + 9, bit)
    for lane in (0, 1):
        for rs in (1, 2):
            # All nine selects vary independently. This covers priority
            # including illegal multi-hot states on either operand port.
            port = f'execute_lane{lane}_bypasser_integer_RS{rs}'
            i = 2 * lane + rs - 1
            inputs[port + '_sel'] = f"stim[8:0] ^ 9'h{(i*0x93)&511:03x}"
            inputs[port + '_port_data'] = word(17, 8 + i)
            outputs.append(f'execute_ctrl1_down_integer_RS{rs}_lane{lane}')
    return cone.module(name, inputs, outputs, 'input wire [17:0] stim', 128)


def gshare(cone, name):
    # Alias PC and history events only at their actual shared RTL drivers.
    controls = ['TrapPlugin_logic_harts_0_trap_pcPort_valid',
                'TrapPlugin_logic_harts_0_trap_historyPort_valid',
                'BtbPlugin_logic_pcPort_valid', 'BtbPlugin_logic_historyPort_valid',
                'early0_BranchPlugin_logic_jumpLogic_doIt',
                'early1_BranchPlugin_logic_jumpLogic_doIt',
                'execute_ctrl3_down_LANE_AGE_lane0', 'execute_ctrl3_down_LANE_AGE_lane1']
    pc = ['TrapPlugin_logic_harts_0_trap_pcPort_payload_pc',
          'early0_BranchPlugin_logic_pcPort_payload_pc', 'early1_BranchPlugin_logic_pcPort_payload_pc',
          'BtbPlugin_logic_pcPort_payload_pc', 'PcPlugin_logic_harts_0_self_flow_payload_pc']
    hist = ['TrapPlugin_logic_harts_0_trap_historyPort_payload_history',
            'early0_BranchPlugin_logic_historyPort_payload_history',
            'early1_BranchPlugin_logic_historyPort_payload_history',
            'BtbPlugin_logic_historyPort_payload_history', 'HistoryPlugin_logic_onFetch_value']
    inputs = {s: f'ctrl[{i}]' for i, s in enumerate(controls)}
    inputs.update({s: f'data[{i*32+31}:{i*32}]' for i, s in enumerate(pc)})
    inputs.update({s: f'data[{i*12+171}:{i*12+160}]' for i, s in enumerate(hist)})
    return cone.module(name, inputs, ['fetch_logic_ctrls_0_down_GSharePlugin_logic_HASH'],
                       'input wire [7:0] ctrl, input wire [219:0] data', 10)


TEST = """
module top;
  reg [17:0] stim;
  reg [7:0] ctrl;
  reg [219:0] data;
  wire [63:0] wb0, wb1;
  wire [127:0] rs0, rs1;
  wire [9:0] gh0, gh1;
  writeback_ref w0(stim[13:0], wb0);
  writeback_new w1(stim[13:0], wb1);
  forwarding_ref f0(stim, rs0);
  forwarding_new f1(stim, rs1);
  gshare_ref g0(ctrl, data, gh0);
  gshare_new g1(ctrl, data, gh1);
  initial begin
    ctrl=0; data=0;
    for (integer i=0; i<262144; i++) begin
      stim=i[17:0]; #1;
      if(wb0!==wb1 || rs0!==rs1) $fatal(1, "forwarding mismatch %h",stim);
    end
    $display("PASS both WB lanes (16384 joint combinations), four operands (262144 each)");
    // Single-bit payloads exercise the PC bit reversal and history slices.
    // Check every combination of the ten operand bits too. Equal-age
    // branch redirects can OR the histories before XOR with the PC.
    for (integer i=0; i<256; i++) begin
      ctrl=i[7:0];
      for (integer p=0; p<1024; p++) begin
        data={{12{p[9]}}, {12{p[8]}}, {12{p[7]}}, {12{p[6]}}, {12{p[5]}},
              {32{p[4]}}, {32{p[3]}}, {32{p[2]}}, {32{p[1]}}, {32{p[0]}}};
        #1;
        if(gh0!==gh1) $fatal(1, "GShare mismatch ctrl=%h payload=%h",ctrl,data);
      end
      for (integer j=0; j<=220; j++) begin
        data=220'd1 << j; #1;
        if(gh0!==gh1) $fatal(1, "GShare mismatch ctrl=%h payload=%h",ctrl,data);
      end
    end
    $display("PASS GShare 256 control settings x (1024 scalar + 221 bit wiring tests)");
    $finish;
  end
endmodule
"""


def check(path, expected):
    # SpinalHDL records the Git revision of the generator's temporary
    # working directory. Only the leading comment block can vary.
    rtl = re.sub(rb'\A(?://[^\n]*\n|\n)*(?=`timescale)', b'', path.read_bytes(), count=1)
    if hashlib.sha256(rtl).hexdigest() != expected:
        raise ValueError(f'Unqualified CPU netlist {path}, revalidate inputs')


def run(base, out, jobs, candidate=None, verilator="verilator"):
    check(base, OLD)
    if candidate is None:
        candidate = out / 'patched.v'
        subprocess.run(['patch', '-F0', '--batch', '-o', str(candidate), str(base), str(PATCH)],
                       cwd=out, check=True)
    check(candidate, NEW)
    sv = out / 'cones.sv'
    modules = []
    for suffix, path in [('ref', base), ('new', candidate)]:
        cone = Cone(path.read_text())
        for f in (writeback, forwarding, gshare):
            modules.append(f(cone, f'{f.__name__}_{suffix}'))
    sv.write_text('`default_nettype none\n' + '\n'.join(modules) + TEST)
    obj = out / 'obj'
    subprocess.run([verilator, '--binary', '--top-module', 'top', '--timing', '-j', str(jobs),
                    '--Mdir', str(obj), str(sv)], cwd=out, check=True, stdout=subprocess.DEVNULL)
    subprocess.run([str(obj / 'Vtop')], cwd=out, check=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('pair', nargs='*', metavar='ARG',
                        help='optional VERILATOR STOCK.v CANDIDATE.v to check a build directly')
    parser.add_argument('--cpu', type=Path, help='apply the timing patch to this stock OS20 netlist')
    parser.add_argument('--output', type=Path, help='keep generated sources in this scratch directory')
    parser.add_argument('--jobs', type=int, default=2)
    args = parser.parse_args()
    if args.pair and (args.cpu or len(args.pair) != 3):
        parser.error('supply VERILATOR STOCK.v CANDIDATE.v or use --cpu STOCK.v')
    base = (args.cpu or BASE).resolve()
    candidate = None
    verilator = 'verilator'
    if args.pair:
        verilator, old, new = args.pair
        base, candidate = Path(old).resolve(), Path(new).resolve()
    if args.output is not None:
        args.output.mkdir(exist_ok=True, parents=True)
        run(base, args.output.resolve(), args.jobs, candidate, verilator)
    else:
        with tempfile.TemporaryDirectory(prefix='os20-check-') as tmp:
            run(base, Path(tmp), args.jobs, candidate, verilator)
