#!/usr/bin/env python3
"""BS launch geometry and rejection of incomplete/corrupt real-run evidence."""
import argparse
import importlib.util
import json
from pathlib import Path
import shutil
import tempfile

ROOT=Path(__file__).resolve().parents[2]
spec=importlib.util.spec_from_file_location('bench_runner',str(ROOT/'benchmark/common/run.py'))
runner=importlib.util.module_from_spec(spec);spec.loader.exec_module(runner)
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--results',type=Path,help='Also mutate copies of an actual LEGOSim v2.0 BS run and require rejection')
a=p.parse_args()
for engine in ['legosim_v2','legosim']:
    runner.ENGINE=engine
    runner.ROOT=ROOT if engine=='legosim_v2' else ROOT/'baselines/legosim'
    runner.BENCH=runner.ROOT/'benchmark'
    for count in [1,2,3,4,20,32]:
        config=runner.configuration('BS','smoke',count)
        phase=config['phase1'];assert len(phase)==count+1
        coords=[tuple(map(int,proc['args'][-2:])) for proc in phase]
        assert len(set(coords))==count+1
        size=int(config['phase2'][0]['args'][1])
        assert all(0<=x<size and 0<=y<size for x,y in coords)
        assert all('/gpus-%d/bin/'%count in (proc['args'][1] if proc['cmd'].endswith('run-sniper') else proc['cmd']) for proc in phase)
        noi=config['phase2'][0]
        assert bool(noi.get('is_noi'))==(engine=='legosim_v2')
        assert ('../noi_bench.txt' if engine=='legosim_v2' else '../bench.txt') in noi['args']
    for count in [0,33]:
        try:runner.configuration('BS','smoke',count)
        except ValueError:pass
        else:raise AssertionError('Unsupported count accepted')
print('PASS BS: counts 1/2/3/4/20/32, unique in-Mesh endpoints, matching binary count, engine protocol separation')
if a.results:
    summary=json.loads((a.results/'summary.json').read_text());assert summary['result']=='PASS' and summary['engine']=='legosim_v2'
    count=summary['communication_validation']['rounds']['1']['workers_completed']
    with tempfile.TemporaryDirectory(prefix='bs-evidence-') as temporary:
        copy=Path(temporary)
        for proc in a.results.glob('proc_p1_t*'):
            dest=copy/proc.name;dest.mkdir()
            for log in proc.glob('*.log'):shutil.copyfile(str(log),str(dest/log.name))
        assert runner.validate_bs(copy,count,'legosim_v2')[0]
        gpu=next(log for log in copy.glob('proc_p1_t*/gpu.*.log') if 'GPU worker=0 complete stages=8' in log.read_text())
        original=gpu.read_text();gpu.write_text(original.replace('GPU worker=0 complete stages=8','GPU worker=0 incomplete stages=7'))
        assert not runner.validate_bs(copy,count,'legosim_v2')[0],'Missing worker incorrectly passed'
        gpu.write_text(original)
        cpu=next(copy.glob('proc_p1_t*/cpu.*.log'));original=cpu.read_text()
        cpu.write_text(original.replace('communication_mismatches=0','communication_mismatches=1'))
        assert not runner.validate_bs(copy,count,'legosim_v2')[0],'Payload failure incorrectly passed'
        cpu.write_text(original.replace('id=1 broadcast_input_bytes','id=9 broadcast_input_bytes'))
        assert not runner.validate_bs(copy,count,'legosim_v2')[0],'Missing stage incorrectly passed'
    print('PASS BS evidence rejects missing worker, payload-integrity failure and missing stage')
