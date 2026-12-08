#!/usr/bin/env python3
"""Optional distributed regression: real payloads, both API orders,1/2/4/8 nodes."""
import datetime,json,subprocess
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
if not (ROOT/'interchiplet/bin/interchiplet_distributed').exists():
    raise SystemExit('Build optional controller first: ./install.sh --distributed --simulators interchiplet,popnet')
base=Path('artifact/results/distributed-regression')/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')
for n in [1,2,4,8]:
    for order in ['functional-first','timing-first']:
        folder=base/('n%d-%s'%(n,order))
        command=[str(ROOT/'benchmark/distributed/run.sh'),'--machines',str(n),'--repeats','1','--bytes','2097152','--timeout','90','--output',str(folder)]
        if order=='timing-first':command.append('--timing-first')
        subprocess.run(command,cwd=str(ROOT),check=True,timeout=100)
        data=json.loads((ROOT/folder/'summary.json').read_text())
        assert data['result']=='PASS' and all(data['checks'].values()),data
print('PASS distributed regression: all nodes/large-payloads/API orders')
