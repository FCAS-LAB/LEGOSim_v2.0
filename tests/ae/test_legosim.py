#!/usr/bin/env python3
"""Explicit optional AE-baseline test; LEGOSim v2.0 CPU-only tests remain unchanged."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT=Path(__file__).resolve().parents[2]
BASE=ROOT/'baselines/legosim'
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--built',action='store_true',help='Also check independently built baseline controller and NoI')
args=parser.parse_args()
subprocess.run([sys.executable,str(BASE/'verify.py')],check=True)
result=dict(ae_source_layout='PASS',source_directory='baselines/legosim',single_version=True)
assert all(not (BASE/name).exists() for name in ['source','work','gem5','scale-sim-v2'])
if args.built:
    work=BASE
    controller=work/'interchiplet/bin/interchiplet'
    help_result=subprocess.run([str(controller),'--help'],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=20)
    help_text=help_result.stdout.decode()
    assert help_result.returncode==0 and '--timeout' in help_text and '--sync-tree' not in help_text,help_text
    path=BASE/'logs/protocol-smoke';path.mkdir(parents=True,exist_ok=True)
    (path/'bench.txt').write_text('100 100 0 0 1 1 4 0\n200 200 1 0 0 1 4 0\n')
    (path/'trace.txt').write_text('')
    cmd=[str(work/'popnet_chiplet/build/popnet'),'-A','2','-c','2','-V','3','-B','12','-O','12','-F','4','-L','1000','-T','10000','-r','1','-R','0','-I','bench.txt','-D','trace.txt','-P']
    p=subprocess.run(cmd,cwd=str(path),env=dict(os.environ,POPNET_WIRE_TRACE='1'),stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=20)
    log=p.stdout.decode(errors='replace');(path/'run.log').write_text(log)
    records=(path/'trace.txt').read_text().splitlines()
    assert p.returncode==0 and len(records)==2,log[-3000:]+'\ntrace='+str(records)
    # Original LEGOSim records both delays in one nine-column transaction row.
    expected=[(100,0,0,1,1),(200,1,0,0,1)]
    for record,header in zip(records,expected):
        fields=record.split()
        assert len(fields)==9 and tuple(map(int,fields[:5]))==header,record
        assert all(float(value)>=0 for value in fields[5:]),record
    original_trace=(path/'trace.txt').read_bytes()
    assert (path/'popnet.log').stat().st_size>0, 'Original per-event logging default must remain available'
    quiet_environment=dict(os.environ,POPNET_WIRE_TRACE='0')
    quiet=subprocess.run(cmd,cwd=str(path),env=quiet_environment,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=20)
    assert quiet.returncode==0 and (path/'trace.txt').read_bytes()==original_trace,quiet.stdout.decode(errors='replace')
    assert (path/'popnet.log').stat().st_size==0,'AE per-event trace must be disabled'
    result.update(controller_help='PASS original multi-round CLI, independent binary',popnet_protocol_smoke='PASS 2 transactions / 2 original combined delay records',ae_logging='PASS quiet/original mode produce byte-identical timing records')
(ROOT/'artifact/results/legosim-validation.json').write_text(json.dumps(result,indent=2)+'\n')
print('PASS LEGOSim AE source'+(' and independent controller/NoI smoke' if args.built else ''))
