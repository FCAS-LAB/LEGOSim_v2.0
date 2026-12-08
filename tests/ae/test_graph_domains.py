#!/usr/bin/env python3
"""Verify native CPU/GPU coordinates agree with both generated physical plans."""
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
ROOT=Path(__file__).resolve().parents[2]
def module(name,path):
    spec=importlib.util.spec_from_file_location(name,str(path));result=importlib.util.module_from_spec(spec);spec.loader.exec_module(result);return result
runner=module('graph_runner',ROOT/'benchmark/common/run.py')
static=module('graph_static',ROOT/'artifact/evaluation/static_domain.py')
records=[]
for name,helper,mode_arg,env_name,domains,simlets in [
    ('PageRank','graph_gpu_coordinates','graph_placement','GRAPH_PLACEMENT',12,36),
    ('BFS','bfs_gpu_coordinates','bfs_layout','BFS_LAYOUT',4,28)]:
    for mode in ['global','domains']:
        selected='row' if name=='PageRank' and mode=='global' else mode
        plan=runner.configuration(name,'ae',**{mode_arg:selected})
        expected=[p['chiplet'] if mode=='domains' else list(map(int,p['args'][:2])) for p in plan['phase1'] if Path(p['cmd']).name==name+'_cu']
        if mode=='domains':
            assert len(static.validate(plan))==domains
            assert len(plan['phase1'])==simlets
        for engine in ['legosim_v2','legosim']:
            source=ROOT if engine=='legosim_v2' else ROOT/'baselines/legosim'
            with tempfile.TemporaryDirectory(prefix='graph-geometry-') as folder:
                path=Path(folder)
                code='#include "'+str(source/'benchmark/common/ae_profile.h')+'"\n#include "'+str(source/'benchmark'/name/(name+'_common.h'))+'"\n#include <cstdio>\nint main(){auto c='+helper+'();for(auto xy:c)std::printf("%d %d\\n",xy[0],xy[1]);}\n'
                (path/'check.cpp').write_text(code)
                subprocess.run(['g++','-std=c++14','-O2',str(path/'check.cpp'),'-o',str(path/'check')],check=True)
                env=dict(os.environ);env[env_name]=selected
                actual=[list(map(int,line.split())) for line in subprocess.check_output([str(path/'check')],env=env).decode().splitlines()]
                assert actual==expected,(name,mode,engine,actual,expected)
                assert len({tuple(xy) for xy in actual})==24
            records.append(dict(benchmark=name,mode=mode,engine=engine,gpus=24,simlets=len(plan['phase1']),result='PASS'))
(ROOT/'artifact/results/graph-domain-geometry.json').write_text(json.dumps(dict(scope='Geometry only; not simulation performance',checks=records),indent=2)+'\n')
print('PASS graph CPU/GPU geometry: original layouts and 12 PageRank / 4 BFS resource-disjoint domains agree in both engines')
