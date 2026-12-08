#!/usr/bin/env python3
"""Run the fixed AE configurations and compare measured wall-clock times."""
import argparse
import collections
import csv
import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
ALIASES = {'MLP':'MLP', 'DLRM':'DLRM', 'ResNet-50':'ResNet-50', 'ResNet':'ResNet-50',
           'PageRank':'PageRank', 'BS':'BS'}


def load(path):
    return json.loads(path.read_text())


def load_targets(path):
    with path.open(newline='') as stream:
        rows=list(csv.DictReader(stream))
    targets={ALIASES.get(row['benchmark'],row['benchmark']):
             float(row['time_reduction_percent']) for row in rows}
    if len(targets)!=len(rows):
        raise ValueError('Duplicate benchmark in paper reference table')
    return targets


def csv_row(row):
    # Presentation precision only; retain full precision for JSON and calculations.
    return {key:format(value,'.2f') if isinstance(value,(int,float)) and not isinstance(value,bool)
            and key.endswith(('_percent','_ratio','_pp')) else value
            for key,value in row.items()}


def save(path, data):
    temp = path.with_suffix('.tmp')
    temp.write_text(json.dumps(data, indent=2)+'\n')
    temp.replace(path)


def command(name, preset, variant, args):
    engine = 'legosim' if variant == 'legosim' else 'legosim_v2'
    sync = 'flat' if variant in ['flat', 'legosim'] else preset['sync']
    cmd = [str(ROOT/'benchmark/run.sh'), '--benchmark', name, '--profile', 'ae',
           '--engine', engine, '--sync', sync, '--load', str(preset['load']),
           '--gpu-count', str(preset.get('gpu_count',20)), '--workers','1',
           '--profile-window', str(preset['profile_window']),
           '--phase-cycles', str(preset['phase_cycles']), '--fanout','2',
           '--locality-threshold','0.5', '--timeout',str(args.timeout),
           '--jobs',str(args.jobs), '--skip-build']
    for key in ['resnet_batch','resnet_packet_images','resnet_layout','resnet_route',
                'moe_transport','moe_locality','moe_microbatch','bfs_layout',
                'graph_iterations','graph_placement','graph_community_gpus',
                'bs_broadcast','pde_halo','pde_buffers']:
        if key in preset:
            cmd += ['--'+key.replace('_','-'),str(preset[key])]
    if engine == 'legosim_v2':
        cmd += ['--progress-period',str(preset.get('progress_period',5000))]
        if 'gpu_progress_period' in preset:
            cmd += ['--gpu-progress-period',str(preset['gpu_progress_period'])]
    return cmd


def packet_bag(path, engine):
    file = path/('bench.txt' if engine=='legosim' else 'noi_bench.txt')
    bag=collections.Counter()
    for line in file.read_text().splitlines():
        fields=line.split()
        if len(fields)!=8:
            raise ValueError('Unexpected packet record: '+str(file))
        bag[tuple(fields[i] for i in [2,3,4,5,6,7])] += 1
    return sorted((list(k),v) for k,v in bag.items())


def topology(config):
    processes=[]
    for p in config['phase1']:
        argv=list(map(str,p['args']))
        if argv[:1]==['--']:
            argv[1]=Path(argv[1]).name
        processes.append([Path(p['cmd']).name,argv,p.get('clock_rate',1),
                          p.get('chiplet'),p.get('domain')])
    network=list(config['phase2'][0]['args'])
    for flag in ['-I','-D']:
        network[network.index(flag)+1]='TRACE'
    return [processes,network,config.get('static_domains')]


def single_gm_evidence(path, summary):
    # Check every logged generation, rather than only the final tree shape.
    tree=summary.get('tree',{})
    observed=[int(tree['gm_nodes'])] if 'gm_nodes' in tree else []
    text=(path/'run.log').read_text(errors='replace')
    observed += [int(n) for n in re.findall(r'\bGMs=(\d+)',text)]
    observed += [int(n) for n in re.findall(r'\[gm-runtime\] started (\d+) GM threads',text)]
    return dict(single_gm_verified=bool(observed) and all(n==1 for n in observed),
                gm_nodes_observed=observed)


def compare(entries, names, targets):
    rows=[]
    for name in names:
        group=[e for e in entries if e['benchmark']==name]
        if not group:
            continue
        times={v:statistics.median(e['summary']['wall_seconds'] for e in group if e['variant']==v)
               for v in sorted(set(e['variant'] for e in group))}
        row=dict(benchmark=name,repeats=min(sum(e['variant']==v for e in group) for v in times),
                 legosim_v2_seconds=times.get('legosim_v2'),flat_seconds=times.get('flat'),
                 legosim_seconds=times.get('legosim'),
                 paper_reduction_percent=targets[name])
        selected='legosim_v2' if 'legosim_v2' in times else ('flat' if 'flat' in times else None)
        row['selected_variant']=selected
        row['reduction_percent']=100*(1-times[selected]/times['legosim']) if selected and 'legosim' in times else None
        row['single_gm_reduction_percent']=100*(1-times['flat']/times['legosim']) if 'flat' in times and 'legosim' in times else None
        evidence=[e for e in group if 'single_gm_verified' in e]
        row['single_gm_verified']=all(e['single_gm_verified'] for e in evidence) if evidence else None
        observed=[n for e in evidence for n in e['gm_nodes_observed']]
        row['maximum_observed_gm_nodes']=max(observed) if observed else None
        for kind,stage,label in [('compute',1,'compute1'),('network',1,'network'),('compute',2,'compute2')]:
            durations=[s['wall_seconds'] for e in group if e['variant']=='legosim'
                       for s in e['summary'].get('stages',[]) if (s['kind'],s['round'])==(kind,stage)]
            row['legosim_'+label+'_seconds']=statistics.median(durations) if durations else None
        row['tree_reduction_percent']=100*(1-times['legosim_v2']/times['flat']) if 'legosim_v2' in times and 'flat' in times else None
        row['paper_difference_pp']=row['reduction_percent']-targets[name] if row['reduction_percent'] is not None else None
        row['input_identity']=len({json.dumps(e['metadata']['run_input_sha256'],sort_keys=True) for e in group})==1
        row['hardware_identity']=len({json.dumps([e['metadata']['cpu_affinity'],e['metadata']['gpu_configuration_sha256'],e['topology']],sort_keys=True) for e in group})==1
        row['output_identity']=len({json.dumps(e['outputs'],sort_keys=True) for e in group})==1
        row['packet_identity']=len({json.dumps(e['packets']) for e in group})==1
        row['runtime_consistency']=all(len({json.dumps(e['runtime'],sort_keys=True) for e in group if e['metadata']['engine']==engine})<=1 for engine in ['legosim_v2','legosim'])
        row['minimum_run_seconds']=min(e['summary']['wall_seconds'] for e in group)
        row['reduction_exceeds_50_percent']=row['reduction_percent'] is not None and row['reduction_percent']>50
        rows.append(row)
    return rows


def main():
    presets=load(HERE/'preset.json')
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--frontier-only',action='store_true',help='VI-D1: compare single-GM MLP against exactly three LEGOSim stages')
    p.add_argument('--benchmarks',nargs='+',default=list(presets))
    p.add_argument('--variants',nargs='+',choices=['legosim_v2','flat','legosim'],default=['legosim_v2','flat','legosim'])
    p.add_argument('--repeat',type=int,default=3)
    p.add_argument('--timeout',type=int,default=14400)
    p.add_argument('--jobs',type=int,default=4)
    p.add_argument('--skip-build',action='store_true')
    p.add_argument('--dry-run',action='store_true')
    p.add_argument('--output',type=Path)
    args=p.parse_args()
    if args.frontier_only:
        args.benchmarks=['MLP'];args.variants=['flat','legosim']
    names=[ALIASES.get(n,n) for n in args.benchmarks]
    if len(set(names))!=len(names) or not all(n in presets for n in names):
        p.error('Select unique benchmarks: '+', '.join(presets))
    if min(args.repeat,args.timeout,args.jobs)<1 or len(set(args.variants))!=len(args.variants):
        p.error('Positive counts and unique variants required')
    targets=load_targets(HERE/'target.csv')
    if set(targets)!=set(presets):
        p.error('Paper reference table and preset benchmarks must match')
    if args.dry_run:
        print(json.dumps([dict(benchmark=n,variant=v,command=command(n,presets[n],v,args)) for n in names for v in args.variants],indent=2))
        return 0
    stamp=datetime.datetime.utcnow().strftime('%Y%m%dT%H%M%SZ')
    out=(args.output or ROOT/'artifact/results/evaluation'/stamp).resolve()
    out.mkdir(parents=True,exist_ok=False)
    record=dict(presets={n:presets[n] for n in names},arguments={k:str(v) if isinstance(v,Path) else v for k,v in vars(args).items()},cpu_affinity=sorted(os.sched_getaffinity(0)),entries=[])
    save(out/'manifest.json',record)
    for name in names:
        if not args.skip_build:
            for engine in sorted(set('legosim' if v=='legosim' else 'legosim_v2' for v in args.variants)):
                cmd=command(name,presets[name],'legosim' if engine=='legosim' else 'legosim_v2',args)
                cmd.remove('--skip-build');cmd+=['--build-only']
                with (out/(name+'.'+engine+'.build.log')).open('w') as log:
                    subprocess.run(cmd,cwd=str(ROOT),stdout=log,stderr=subprocess.STDOUT,check=True)
        for rep in range(args.repeat):
            order=args.variants[rep%len(args.variants):]+args.variants[:rep%len(args.variants)]
            for variant in order:
                cmd=command(name,presets[name],variant,args)+['--experiment',out.name]
                log_path=out/('%s.%s.r%d.log'%(name,variant,rep+1))
                print('START',name,variant,'repeat',rep+1,flush=True)
                with log_path.open('w') as log:
                    child=subprocess.run(cmd,cwd=str(ROOT),stdout=log,stderr=subprocess.STDOUT)
                text=log_path.read_text(errors='replace')
                matches=re.findall(r'^PASS \S+ (.+) \([0-9.]+s\)$',text,re.M)
                if child.returncode or not matches:
                    raise RuntimeError('Run failed; see '+str(log_path))
                path=Path(matches[-1]);summary=load(path/'summary.json');metadata=load(path/'metadata.json')
                if metadata['engine']=='legosim' and [(s['kind'],s['round']) for s in summary.get('stages',[])]!=[('compute',1),('network',1),('compute',2)]:
                    raise RuntimeError('LEGOSim must execute exactly compute1/network1/compute2')
                entry=dict(benchmark=name,variant=variant,repeat=rep+1,path=str(path),command=cmd,metadata=metadata,summary=summary,
                           topology=topology(load(path/'bench.yml')),
                           packets=packet_bag(path,metadata['engine']),
                           outputs=sorted(set(hashlib.sha256(f.read_bytes()).hexdigest() for f in path.rglob('ae_OUTPUT.bin'))),
                           runtime=[metadata.get('controller_binary_sha256'),metadata.get('gpu_runtime_sha256'),metadata.get('backend_patch_sha256')])
                if variant=='flat' or (name=='MLP' and variant=='legosim_v2'):
                    entry.update(single_gm_evidence(path,summary))
                    if not entry['single_gm_verified']:
                        raise RuntimeError('Single-GM comparison encountered a hierarchy or missing GM evidence: '+str(path))
                if not entry['outputs'] or not metadata.get('run_input_sha256'):
                    raise RuntimeError('Missing application input/output evidence: '+str(path))
                record['entries'].append(entry)
                save(out/'manifest.json',record)
                print('DONE',name,variant,summary['wall_seconds'],flush=True)
    rows=compare(record['entries'],names,targets)
    save(out/'comparison.json',rows)
    with (out/'comparison.csv').open('w',newline='') as f:
        writer=csv.DictWriter(f,fieldnames=list(rows[0]));writer.writeheader();writer.writerows(csv_row(row) for row in rows)
    for row in rows:
        print(row['benchmark'],'overall reduction',row['reduction_percent'],'single-GM reduction',row['single_gm_reduction_percent'],'tree reduction',row['tree_reduction_percent'])
    print(out)
    return int(any(not row[k] for row in rows for k in ['input_identity','hardware_identity','output_identity','packet_identity','runtime_consistency']))


if __name__=='__main__':
    try:
        sys.exit(main())
    except (OSError,ValueError,RuntimeError,subprocess.CalledProcessError) as error:
        print(error,file=sys.stderr)
        sys.exit(1)
