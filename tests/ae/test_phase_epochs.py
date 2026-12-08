#!/usr/bin/env python3
"""Real controller/popnet check: quiescent reconfiguration must preserve timing."""
from pathlib import Path
import datetime,json,os,subprocess
ROOT=Path(__file__).resolve().parents[2]
base=ROOT/'artifact/results/phase-epochs-check'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')
base.mkdir(parents=True)
common=[str(ROOT/'benchmark/phase_locality/run.sh'),'--execution','quiescent','--phases','2','--rounds','40','--bytes','4096','--warmup-bytes','4096','--profile-window','40000','--phase-cycles','400000']
rows=[]
for name,extra in [('independent',[]),('shared',['--force-shared'])]:
    path=base/name
    subprocess.run(common+extra+['--output',str(path)],cwd=str(ROOT),check=True,timeout=90)
    row=json.loads((path/'summary.json').read_text())[0];assert row['result']=='PASS'
    # A changed locality phase must publish the new profile at 440k, not 800k.
    changed=next(p for p in row['profiles']if p['start']==400000)
    assert changed['installed_at_drained_boundary']==440000,changed
    rows.append(row)
assert rows[0]['traffic_sha256']==rows[1]['traffic_sha256']
assert rows[0]['completion_trace_sha256']==rows[1]['completion_trace_sha256'],'Independent subnets changed packet timing'
assert rows[0]['target_cycles']==rows[1]['target_cycles']
assert [s['domains']for s in rows[0]['segments']]==[1,4,1,4]
assert all(s['domains']==1 for s in rows[1]['segments'])
print('PASS quiescent epochs: timely repartition, exact packet sizes/delivery, identical shared/split completion trace and target cycles')
