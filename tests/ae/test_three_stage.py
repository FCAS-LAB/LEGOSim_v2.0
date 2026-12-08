#!/usr/bin/env python3
"""Check AE stage count even when the original convergence test is not met."""
from pathlib import Path
import json,subprocess,tempfile,re,os
ROOT=Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory(prefix='legosim-three-stage-') as directory:
    path=Path(directory)
    process=dict(cmd='/bin/true',args=[],log='noop.log',is_to_stdout=False,clock_rate=1)
    (path/'bench.yml').write_text(json.dumps(dict(phase1=[process],phase2=[process])))
    (path/'delayInfo.txt').write_text('')
    result=subprocess.run([str(ROOT/'baselines/legosim/interchiplet/bin/interchiplet'),'bench.yml','--ae-three-stage','-t','5','-e','1e-12'],cwd=str(path),env=dict(os.environ,SIMULATOR_ROOT=str(ROOT/'baselines/legosim')),stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=30)
    text=result.stdout.decode(errors='replace')
    assert result.returncode==0,text
    assert re.findall(r'AE_STAGE (compute|network) (\d+) elapsed_ns',text)==[('compute','1'),('network','1'),('compute','2')],text
    assert 'compute_rounds=2 network_rounds=1 converged=false' in text,text
    assert 'Round 2 Phase 2' not in text and 'Round 3 Phase 1' not in text,text
print('PASS fixed LEGOSim compute/network/compute stages, independent of convergence')
