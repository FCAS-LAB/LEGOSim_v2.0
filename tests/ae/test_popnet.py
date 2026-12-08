#!/usr/bin/env python3
"""Fixed-input serial/parallel reference with contention, credits and map reload."""
import os
from pathlib import Path
import subprocess
import tempfile
import threading
import json

ROOT = Path(__file__).resolve().parents[2]

def run(workers, special=False, reconfigure=False, idle_gap=False, single_domain=False):
    path = ROOT / 'artifact' / 'results' / ('popnet-w%d-s%d-r%d-g%d' % (workers, special, reconfigure, idle_gap))
    if single_domain:path=path.with_name(path.name+'-one-gm')
    path.mkdir(parents=True, exist_ok=True)
    if (path/'reloaded').exists(): (path/'reloaded').unlink()
    # Multiple simultaneous sources share destinations, output links and shallow VCs.
    lines=[]
    for t in [100, 110, 120, 300]:
        for x in range(4):
            for y in range(4):
                dx,dy = ((x+2)%4,3-y)
                if (x,y)==(dx,dy): dy=(dy+1)%4
                lines.append('%d 0 %d %d %d %d 65 %d\n' % (t,x,y,dx,dy,0x10000 if special else 0))
    if idle_gap: lines=['100 0 0 0 1 0 3 0\n','10000 0 3 0 3 1 2 0\n']
    (path/'bench.txt').write_text(''.join(lines))
    def mapping(version, rows):
        text='version %d\n'%version
        for x in range(4):
            for y in range(4): text += '%d %d %d\n'%(x,y,0 if single_domain else x if rows else 2*(x//2)+y//2)
        (path/'domains.tmp').write_text(text)
        (path/'domains.tmp').replace(path/'domains.txt')
    mapping(1,False)
    trace=path/'trace.txt'; trace.write_text('')
    env=os.environ.copy(); env.update(LEGOSIM_V2_NOI_WORKERS=str(workers),LEGOSIM_V2_NOI_PARTITION_FILE=str(path/'domains.txt'),LEGOSIM_V2_NOI_STATS=str(path/'stats.txt'))
    cmd=[str(ROOT/'popnet_chiplet/build/popnet'),'-A','4','-c','2','-V','3','-B','2','-O','2','-F','4','-L','1000','-T','100000','-r','1','-R','0','-I',str(path/'bench.txt'),'-D',str(trace),'-P']
    proc=subprocess.Popen(cmd,cwd=str(path),env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,universal_newlines=True,bufsize=1)
    log=[]; cycles=[]; timing_errors=[]; seen_records=[0]
    def bridge():
        for line in proc.stdout:
            log.append(line)
            if line.startswith('[INTERCMD] CYCLE '):
                cycle=int(line.split()[-1]); cycles.append(cycle)
                current=trace.read_text().splitlines()
                for record in current[seen_records[0]:]:
                    fields=list(map(int,record.split()))
                    if fields[0]+max(fields[-2:]) < cycle:
                        timing_errors.append((cycle,record))
                seen_records[0]=len(current)
                if reconfigure and cycle >= 105 and not (path/'reloaded').exists():
                    mapping(2,True); (path/'reloaded').touch()
                proc.stdin.write('[INTERCMD] SYNC %d %d\n' % (cycle, cycle+20)); proc.stdin.flush()
    thread=threading.Thread(target=bridge); thread.daemon=True; thread.start()
    try: status=proc.wait(timeout=40)
    except subprocess.TimeoutExpired:
        proc.kill(); thread.join(3); raise AssertionError('Popnet timed out')
    thread.join(3); (path/'run.log').write_text(''.join(log))
    assert status==0, 'Popnet failed (%s): '%status+''.join(log[-15:])
    records=[tuple(map(int,line.split())) for line in trace.read_text().splitlines()]
    assert not timing_errors, 'Completion timestamp precedes its NoI notification: '+str(timing_errors[:3])
    assert len(records)==len(lines)*(1 if special else 2), (len(records),len(lines))
    stats=dict(line.split() for line in (path/'stats.txt').read_text().splitlines())
    assert not reconfigure or stats['partition_version']=='2'
    if workers>1 and not special:
        assert int(stats['parallel_rounds'])>0
    if special:
        assert int(stats['serial_rounds'])>0
    return records, stats

if __name__=='__main__':
    results=[]
    for special,reconfig,gap in [(False,False,False),(False,True,False),(True,False,False),(False,False,True)]:
        ref,stats1=run(1,special,reconfig,gap)
        for workers in [2,4]:
            got,stats=run(workers,special,reconfig,gap)
            assert got==ref, 'Serial/parallel timing or event ordering differs'
            results.append(dict(workers=workers,special=special,reconfigure=reconfig,idle_gap=gap,records=len(got),stats=stats))
    ref,_=run(1,single_domain=True)
    for workers in [2,4]:
        got,stats=run(workers,single_domain=True)
        assert got==ref and int(stats['domains'])==1 and int(stats['router_execution_groups'])>1
        results.append(dict(workers=workers,single_gm=True,records=len(got),stats=stats))
    out=ROOT/'artifact/results/popnet-validation.json';out.write_text(json.dumps(results,indent=2)+'\n')
    print('PASS popnet serial/2/4 workers: shared-link contention, credit pressure, in-flight repartition, special-protocol fallback')
