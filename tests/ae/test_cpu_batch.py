#!/usr/bin/env python3
"""Real Sniper scatter/gather: shared links, late payloads and repeated flows."""
import json
import os
import re
from pathlib import Path
import subprocess
import uuid

ROOT=Path(__file__).resolve().parents[2]
BIN=ROOT/'tests/ae/cpu_batch'
subprocess.run(['g++','-std=c++11','-O2','-I'+str(ROOT/'interchiplet/includes'),
                str(ROOT/'tests/ae/test_cpu_batch.cpp'),str(ROOT/'interchiplet/lib/libinterchiplet_c.a'),
                '-pthread','-o',str(BIN)],check=True)
results=[]
run_id=uuid.uuid4().hex[:8]
for tree,workers,period in [(False,1,5000),(False,4,5000),(True,4,5000),(True,4,64)]:
    path=ROOT/'artifact/results/cpu-batch-validation'/run_id/('tree%d-io%d-p%d'%(tree,workers,period))
    path.mkdir(parents=True,exist_ok=True)
    for name in ['noi_bench.txt','noi_trace.txt']:(path/name).write_text('')
    def proc(cmd,args,log,**extra):
        return dict(cmd=str(cmd),args=list(map(str,args)),log=log,is_to_stdout=False,clock_rate=1,**extra)
    phase=[proc(ROOT/'snipersim/run-sniper',['--',BIN,'cpu'],'cpu.log')]
    for i in range(4):phase.append(proc(BIN,['peer',i],'peer%d.log'%i))
    args=['-A','3','-c','2','-V','3','-B','2','-O','2','-F','4','-L','1000','-T','1000000000','-r','1','-R','0','-I','../noi_bench.txt','-D','../noi_trace.txt','-P']
    config=dict(phase1=phase,phase2=[proc(ROOT/'popnet_chiplet/build/popnet',args,'noi.log',is_noi=True)])
    (path/'bench.yml').write_text(json.dumps(config,indent=2)+'\n')
    command=[str(ROOT/'interchiplet/bin/interchiplet'),'./bench.yml','--debug','--noi-workers','1','--progress-period',str(period)]
    if tree:command+=['--sync-tree','--sync-tree-fanout','2','--sync-tree-profile-window','1000','--sync-tree-phase-cycles','10000']
    env=dict(os.environ,SIMULATOR_ROOT=str(ROOT),POPNET_WIRE_TRACE='0',LEGOSIM_V2_BATCH_IO_WORKERS=str(workers))
    with (path/'run.log').open('w') as log:
        r=subprocess.run(command,cwd=str(path),env=env,stdout=log,stderr=subprocess.STDOUT,timeout=120)
    text=(path/'run.log').read_text()
    assert r.returncode==0 and 'End of Simulation' in text,text[-5000:]
    cpu=(path/'proc_p1_t0/cpu.log').read_text()
    assert cpu.count('PASS_BATCH round=')==2,cpu[-5000:]
    assert cpu.count('Batch IO workers=%d messages=4'%workers)==4,cpu[-5000:]
    events=(path/'noi_bench.txt').read_text().splitlines()
    assert len(events)==16,len(events)
    assert text.count('Batch begin thread 0 members 4')==4
    assert text.count('Batch member done thread 0 remaining 0')==4
    pending=[];begin=None;finished=0
    for line in text.splitlines():
        m=re.search(r'Batch begin thread 0 members 4 cycle ([0-9.e+]+)',line)
        if m:
            assert begin is None
            begin=float(m[1]);pending=[]
        m=re.search(r'Batch member done thread 0 remaining (\d+) at cycle ([0-9.e+]+)',line)
        if m:
            pending.append(float(m[2]));assert int(m[1])==4-len(pending)
        m=re.search(r'Release simulation thread 0 at cycle ([0-9.e+]+)',line)
        if m:
            assert begin is not None and len(pending)==4
            assert float(m[1])==max([begin]+pending),line
            begin=None;finished+=1
    assert begin is None and finished==4
    if tree:
        profile=dict(line.split() for line in (path/'sync_tree_profile.txt').read_text().splitlines() if len(line.split())==2)
        assert profile['late_clamped_records']=='0',profile
    results.append(dict(tree=tree,io_workers=workers,progress_period=period,events=len(events),result='PASS',path=str(path.relative_to(ROOT))))
    print('PASS cpu batch',results[-1],flush=True)
(ROOT/'artifact/results/cpu-batch-validation.json').write_text(json.dumps(results,indent=2)+'\n')
