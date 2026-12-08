#!/usr/bin/env python3
"""Check fixed AE plans, engine separation and comparison identity checks."""
import copy
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
from types import SimpleNamespace

ROOT=Path(__file__).resolve().parents[2]
def module(name,path):
    spec=importlib.util.spec_from_file_location(name,str(path))
    result=importlib.util.module_from_spec(spec);spec.loader.exec_module(result)
    return result

evaluation=module('evaluation',ROOT/'artifact/evaluation/run.py')
runner=module('runner',ROOT/'benchmark/common/run.py')
static=module('domains',ROOT/'artifact/evaluation/static_domain.py')
presets=json.loads((ROOT/'artifact/evaluation/preset.json').read_text())
args=SimpleNamespace(timeout=14400,jobs=4)
for name,preset in presets.items():
    config=runner.configuration(name,'ae',preset.get('gpu_count',20),preset['load'],
        preset.get('resnet_batch',0),gpu_progress_period=preset.get('gpu_progress_period'),
        moe_transport=preset.get('moe_transport','dram'),moe_locality=preset.get('moe_locality','global'),
        resnet_layout=preset.get('resnet_layout','shared'),graph_placement=preset.get('graph_placement','row'),
        bfs_layout=preset.get('bfs_layout','global'))
    assert len(config['phase1'])==preset['simlets'],name
    assert 20<=len(config['phase1'])<=50
    if preset['sync']=='static':
        static.validate(config)
    for variant in ['legosim_v2','flat','legosim']:
        cmd=evaluation.command(name,preset,variant,args)
        assert cmd[cmd.index('--load')+1]==str(preset['load'])
        assert ('--progress-period' in cmd)==(variant!='legosim')
        assert ('--gpu-progress-period' in cmd)==(variant!='legosim' and 'gpu_progress_period' in preset)
        assert cmd[cmd.index('--sync')+1]==('flat' if variant in ['flat','legosim'] else preset['sync'])

entry=dict(benchmark='BFS',variant='legosim_v2',summary=dict(wall_seconds=700),
           metadata=dict(engine='legosim_v2',run_input_sha256={'input':'same'},cpu_affinity=[0,1],gpu_configuration_sha256={'config':'same'}),
           topology=['same'],outputs=['same'],packets=[['flow',2]],runtime=['legosim-v2-runtime'])
pair=[entry,copy.deepcopy(entry)]
pair[1].update(variant='legosim',summary=dict(wall_seconds=1200),runtime=['legosim-runtime'])
pair[1]['metadata']['engine']='legosim'
row=evaluation.compare(pair,['BFS'],{'BFS':46.44})[0]
assert all(row[k] for k in ['input_identity','hardware_identity','output_identity','packet_identity','runtime_consistency'])
for field,key,bad in [('input_identity','run_input_sha256',{'input':'different'}),('hardware_identity','cpu_affinity',[2,3])]:
    changed=copy.deepcopy(pair);changed[1]['metadata'][key]=bad
    assert not evaluation.compare(changed,['BFS'],{'BFS':46.44})[0][field]
for key in ['outputs','packets']:
    changed=copy.deepcopy(pair);changed[1][key]=['different']
    assert not evaluation.compare(changed,['BFS'],{'BFS':46.44})[0]['output_identity' if key=='outputs' else 'packet_identity']
changed=copy.deepcopy(pair);changed[1]['summary']['wall_seconds']=1500
assert evaluation.compare(changed,['BFS'],{'BFS':46.44})[0]['reduction_exceeds_50_percent']
result=subprocess.run([str(ROOT/'evaluate.sh'),'--dry-run'],stdout=subprocess.PIPE,stderr=subprocess.PIPE,check=True)
assert len(json.loads(result.stdout.decode()))==24
# A flat-only LEGOSim v2.0 selection must still report replay-elimination benefit.
flat=copy.deepcopy(entry);flat.update(benchmark='MLP',variant='flat',single_gm_verified=True,gm_nodes_observed=[1,1])
lego=copy.deepcopy(pair[1]);lego['benchmark']='MLP'
lego['summary']['stages']=[dict(kind='compute',round=1,wall_seconds=580),
                          dict(kind='network',round=1,wall_seconds=40),
                          dict(kind='compute',round=2,wall_seconds=580)]
row=evaluation.compare([flat,lego],['MLP'],{'MLP':47.426991150442475})[0]
assert abs(row['reduction_percent']-100*(1-700/1200))<1e-10
assert row['selected_variant']=='flat' and row['single_gm_verified']
assert row['single_gm_reduction_percent']==row['reduction_percent']
assert row['legosim_compute1_seconds']==580 and row['legosim_network_seconds']==40
import tempfile
with tempfile.TemporaryDirectory(prefix='single-gm-evidence-') as folder:
    path=Path(folder);summary=dict(tree=dict(gm_nodes='1'))
    (path/'run.log').write_text('[sync-tree] rebuild #1: GMs=2\n[sync-tree] rebuild #2: GMs=1\n')
    assert not evaluation.single_gm_evidence(path,summary)['single_gm_verified']
    (path/'run.log').write_text('[sync-tree] rebuild #1: GMs=1\n[gm-runtime] started 1 GM threads\n')
    assert evaluation.single_gm_evidence(path,summary)['single_gm_verified']
result=subprocess.run([str(ROOT/'evaluate.sh'),'--frontier-only','--dry-run'],stdout=subprocess.PIPE,stderr=subprocess.PIPE,check=True)
plans=json.loads(result.stdout.decode());assert len(plans)==2
assert [p['variant'] for p in plans]==['flat','legosim']
assert all(p['benchmark']=='MLP' for p in plans)
print('PASS AE presets, 24 application plans, VI-D1 two-mode comparison and all-generation GM evidence')
