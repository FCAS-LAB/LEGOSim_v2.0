#!/usr/bin/env python3
import os
from pathlib import Path
import subprocess
import json

ROOT=Path(__file__).resolve().parents[2]

def run(workers):
    path=ROOT/'artifact/results'/('integration-w%d'%workers)
    path.mkdir(parents=True,exist_ok=True)
    lines=['phase1:']
    for x in range(4):
        for y in range(4):
            lines += ['  - cmd: '+json.dumps(str(ROOT/'tests/ae/simlet')),
                      '    args: ["%d", "%d"]'%(x,y),
                      '    log: "simlet.%d.%d.log"'%(x,y),
                      '    is_to_stdout: false','    clock_rate: 1']
    args=['-A','4','-c','2','-V','3','-B','4','-O','4','-F','4','-L','1000','-T','10000000','-r','1','-R','0','-I','../noi_bench.txt','-D','../noi_trace.txt','-P']
    lines += ['phase2:','  - cmd: '+json.dumps(str(ROOT/'popnet_chiplet/build/popnet')),
              '    args: '+json.dumps(args),'    log: "popnet.log"',
              '    is_to_stdout: false','    clock_rate: 1','    is_noi: true']
    (path/'bench.yml').write_text('\n'.join(lines)+'\n')
    for name in ['noi_bench.txt','noi_trace.txt']:
        (path/name).write_text('')
    env=os.environ.copy();env['SIMULATOR_ROOT']=str(ROOT)
    env['PHASE_LOCALITY_PHASES']='3';env['PHASE_LOCALITY_ROUNDS']='9'
    env.pop('INTERCHIPLET_SKIP_GM_STOP',None)
    cmd=[str(ROOT/'interchiplet/bin/interchiplet'),'./bench.yml','--sync-tree','--sync-tree-fanout','4','--sync-tree-profile-window','6000','--sync-tree-phase-cycles','20000','--sync-tree-locality-threshold','0.95','--noi-workers',str(workers)]
    with (path/'run.log').open('w') as log:
        try: result=subprocess.run(cmd,cwd=str(path),env=env,stdout=log,stderr=subprocess.STDOUT,timeout=90)
        except subprocess.TimeoutExpired: raise AssertionError('Integration timed out; see '+str(path/'run.log'))
    text=(path/'run.log').read_text()
    assert result.returncode==0 and 'End of Simulation' in text,text[-3000:]
    profile=(path/'sync_tree_profile.txt').read_text()
    records=(path/'noi_bench.txt').read_text().splitlines()
    assert len(records)==3*9*2*8, len(records)
    counts={}
    for line in profile.splitlines():
        words=line.split()
        if len(words)==2: counts[words[0]]=words[1]
    assert int(counts['tree_rebuilds'])>=2
    assert int(counts['late_clamped_records'])==0, counts
    stats=dict(line.split() for line in (path/'noi_parallel_stats.txt').read_text().splitlines())
    assert int(stats['partition_loads'])>=2
    if workers>1: assert int(stats['parallel_rounds'])>0
    return dict(workers=workers,events=len(records),tree=counts,network=stats)

if __name__=='__main__':
    failure_path=ROOT/'artifact/results/child-failure'
    failure_path.mkdir(parents=True,exist_ok=True)
    (failure_path/'bench.yml').write_text('phase1:\n  - cmd: /bin/false\n    args: []\n    log: child.log\n    is_to_stdout: false\n    clock_rate: 1\nphase2: []\n')
    failure=subprocess.run([str(ROOT/'interchiplet/bin/interchiplet'),'./bench.yml'],cwd=str(failure_path),stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=10)
    assert failure.returncode!=0, 'Failed child must fail the controller'
    subprocess.run(['g++','-std=c++11','-O2','-I'+str(ROOT/'interchiplet/includes'),str(ROOT/'tests/ae/simlet.cpp'),'-o',str(ROOT/'tests/ae/simlet')],check=True)
    results=[run(1),run(4)]
    (ROOT/'artifact/results/integration-validation.json').write_text(json.dumps(results,indent=2)+'\n')
    print('PASS integration: 16 simlets, alternating locality, profiling, rebuild, network map update, exact-once drain, no late clamps')
