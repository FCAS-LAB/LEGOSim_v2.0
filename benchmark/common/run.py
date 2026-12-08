#!/usr/bin/env python3
"""Build and run application benchmarks with the selected engine and configuration."""
import argparse
import datetime
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import signal
import struct
import math
import random
import subprocess
import sys
import time
import uuid

ARTIFACT_ROOT = Path(__file__).resolve().parents[2]
ROOT = ARTIFACT_ROOT
BENCH = ROOT/'benchmark'
PAPER = ['MLP','DLRM','ResNet-50','MoE','BFS','PageRank','PDE','BS']
ENGINE = 'legosim_v2'
GPU_CONFIG = 'SM2_GTX480'

def process(cmd, args, log, gpu=False):
    p = dict(cmd=str(cmd),args=list(map(str,args)),log=log,is_to_stdout=False,clock_rate=1)
    if gpu: p['pre_copy']=str(ROOT/'gpgpu-sim/configs/tested-cfgs'/GPU_CONFIG/'*')
    return p

def configuration(name, profile, gpu_count=4, load=1, resnet_batch=0, cpu_communication='serial',gpu_progress_period=None,moe_transport='dram',moe_locality='global',resnet_layout='shared',graph_placement='row',bfs_layout='global'):
    base=BENCH/name/'build'/profile/'bin'
    if profile=='ae': base=BENCH/name/'build/ae'/('load-%d'%load)/'bin'
    if name=='BS':
        parent=BENCH/name/'build'/profile
        if profile=='ae': parent=parent/('load-%d'%load)
        base=parent/('gpus-%d'%gpu_count)/'bin'
    phase=[]
    def cpu(binary,x,y,*extra):
        phase.append(process(ROOT/'snipersim/run-sniper',['--',base/binary,x,y]+list(extra),'cpu.%d.%d.log'%(x,y)))
    def gpu(binary,x,y,*extra):
        phase.append(process(base/binary,[x,y]+list(extra),'gpu.%d.%d.log'%(x,y),True))
        if ENGINE=='legosim_v2' and gpu_progress_period is not None:phase[-1]['progress_period']=gpu_progress_period
    def native(binary,x,y,*extra):
        phase.append(process(base/binary,[x,y]+list(extra),'native.%d.%d.log'%(x,y)))
    if name=='BS':
        spec=importlib.util.spec_from_file_location('bs_topology',str(BENCH/name/'BS_topology.py'))
        topology=importlib.util.module_from_spec(spec);spec.loader.exec_module(topology)
        workers,coordinator,size=topology.layout(gpu_count)
        for x,y in workers: gpu('BS_cu',x,y)
        cpu('BS_c',*coordinator)
    elif profile=='ae':
        coords=[(x,y) for x in range(5) for y in range(5) if (x,y)!=(0,0)]
        size=6
        if name=='BFS' and bfs_layout=='domains':
            size=8
            for d in range(4):
                ox,oy=2*(d//2),4*(d%2)
                cpu('BFS_c',ox,oy);phase[-1].update(chiplet=[ox,oy],domain=d)
                for dx,dy in [(0,1),(0,2),(0,3),(1,0),(1,1),(1,2)]:
                    gpu('BFS_cu',ox+dx,oy+dy);phase[-1].update(chiplet=[ox+dx,oy+dy],domain=d)
        elif name=='PageRank' and graph_placement=='halves':
            local=[(0,1),(0,2),(0,3),(0,4),(0,5),(1,0),(1,1),(1,2),(1,3),(1,4),(1,5),(2,0)]
            for d in range(2):
                x=3*d
                cpu('PageRank_c',x,0);phase[-1].update(chiplet=[x,0],domain=d)
                for dx,dy in local:
                    gpu('PageRank_cu',x+dx,dy);phase[-1].update(chiplet=[x+dx,dy],domain=d)
        elif name=='PageRank' and graph_placement=='paired':
            size=8
            for d in range(12):
                x,y=2*(d//4),2*(d%4)
                for i in range(2):
                    cpu('PageRank_c',x,y+i);phase[-1].update(chiplet=[x,y+i],domain=d)
                    gpu('PageRank_cu',x+1,y+i);phase[-1].update(chiplet=[x+1,y+i],domain=d)
        elif name=='PageRank' and graph_placement=='domains':
            for d in range(12):
                x,y=d//2,3*(d%2)
                cpu('PageRank_c',x,y);phase[-1].update(chiplet=[x,y],domain=d)
                for dy in [1,2]:gpu('PageRank_cu',x,y+dy);phase[-1].update(chiplet=[x,y+dy],domain=d)
        elif name in ['BFS','PageRank','DLRM']:
            host,device={'BFS':('BFS_c','BFS_cu'),'PageRank':('PageRank_c','PageRank_cu'),'DLRM':('DLRM','dlrm_cu')}[name]
            cpu(host,0,0)
            for x,y in coords: gpu(device,x,y,*([0,0] if name=='DLRM' else []))
        elif name=='PDE':
            cpu('PDE_c',5,5,cpu_communication)
            for x in range(5):
                for y in range(5): gpu('PDE_cu',x,y)
        elif name=='MoE':
            if moe_locality=='domains':
                size=8
                for d in range(4):
                    ox,oy=2*(d//2),4*(d%2)
                    cpu('moe',ox,oy,d);phase[-1].update(chiplet=[ox,oy],domain=d)
                    for dx,dy in [(0,1),(0,2),(0,3),(1,0),(1,1),(1,2)]:
                        gpu('moe_cu',ox+dx,oy+dy);phase[-1].update(chiplet=[ox+dx,oy+dy],domain=d)
            else:
                cpu('moe',5,5)
                if moe_transport=='dram':native('dram',5,4)
                for x,y in coords:gpu('moe_cu',x,y)
        elif name=='ResNet-50':
            batch=resnet_batch or 16*load
            if resnet_layout=='domains':
                for x in range(5):
                    cpu('resnet_c',x,5,batch);phase[-1].update(chiplet=[x,5],domain=x)
                    native('cim',x,0,batch);phase[-1].update(chiplet=[x,0],domain=x)
                    for y in range(1,5):gpu('resnet_cu',x,y,batch);phase[-1].update(chiplet=[x,y],domain=x)
            else:
                cpu('resnet_c',5,5,batch);native('cim',1,0,5*batch)
                for x in range(5):
                    for y in range(1,5):gpu('resnet_cu',x,y,batch)
        elif name=='MLP':
            cpu('mlp_c',5,5);native('dsa',5,4)
            for x in range(3):
                for y in range(6): gpu('mlp_cu',x,y)
        else: raise ValueError('AE profile supports the eight paper benchmarks')
    elif name=='matmul':
        size=2;cpu('matmul_c',0,0)
        for x,y in [(0,1),(1,0),(1,1)]: gpu('matmul_cu',x,y)
    elif name in ['BFS','PageRank','PDE','DLRM']:
        size=3
        names={'BFS':('BFS_c','BFS_cu'),'PageRank':('PageRank_c','PageRank_cu'),'PDE':('PDE_c','PDE_cu'),'DLRM':('DLRM','dlrm_cu')}
        host,device=names[name];cpu(host,0,0)
        coords=([(0,1),(1,0),(1,1),(0,2),(1,2),(2,0)] if name=='BFS' else [(x,y) for x in range(3) for y in range(3) if (x,y)!=(0,0)])
        for x,y in coords: gpu(device,x,y,*([0,0] if name=='DLRM' else []))
    elif name=='MoE':
        size=3;cpu('moe',1,2);native('dram',1,1)
        for x,y in [(0,0),(0,1),(0,2),(2,0),(2,1),(2,2)]: gpu('moe_cu',x,y)
    elif name=='MLP':
        size=6;cpu('mlp_c',5,5);native('dsa',5,4)
        dim=1 if profile=='smoke' else 3
        for x in range(dim):
            for y in range(2*dim): gpu('mlp_cu',x,y)
    elif name=='ResNet-50':
        size=6;batch=1 if profile=='smoke' else 2
        cpu('resnet_c',5,5,batch);native('cim',1,0,batch)
        for y in range(1,5): gpu('resnet_cu',0,y,batch)
    else: raise ValueError(name)
    bench,trace=('noi_bench.txt','noi_trace.txt') if ENGINE=='legosim_v2' else ('bench.txt','delayInfo.txt')
    args=['-A',str(size),'-c','2','-V','4','-B','12','-O','12','-F','4','-L','1000','-T','1000000000000','-r','1','-R','0','-I','../'+bench,'-D','../'+trace,'-P']
    noi=process(ROOT/'popnet_chiplet/build/popnet',args,'noi.stdout.log')
    if ENGINE=='legosim_v2':noi['is_noi']=True
    result=dict(phase1=phase,phase2=[noi],bench_file='./bench.txt',delayinfo_file='./delayInfo.txt')
    if name=='PageRank' and graph_placement=='halves':
        result['static_domains']=[dict(routers=[3*d,0,3*d+2,5]) for d in range(2)]
    if name=='PageRank' and graph_placement=='paired':
        result['static_domains']=[dict(routers=[2*(d//4),2*(d%4),2*(d//4)+1,2*(d%4)+1]) for d in range(12)]
    if name=='PageRank' and graph_placement=='domains':
        result['static_domains']=[dict(routers=[d//2,3*(d%2),d//2,3*(d%2)+2]) for d in range(12)]
    if name=='BFS' and bfs_layout=='domains':
        result['static_domains']=[dict(routers=[2*(d//2),4*(d%2),2*(d//2)+1,4*(d%2)+3]) for d in range(4)]
    if name=='MoE' and moe_locality=='domains':
        result['static_domains']=[dict(routers=[2*(d//2),4*(d%2),2*(d//2)+1,4*(d%2)+3]) for d in range(4)]
    if name=='ResNet-50' and resnet_layout=='domains':
        result['static_domains']=[dict(routers=[x,0,x,5]) for x in range(5)]
    return result

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def execute(cmd,cwd,log,timeout=None):
    with log.open('w') as output:
        proc=subprocess.Popen(list(map(str,cmd)),cwd=str(cwd),stdout=output,stderr=subprocess.STDOUT,start_new_session=True)
        started=time.monotonic();position=0;tail='';reason=None
        while proc.poll() is None:
            with log.open(errors='replace') as current:
                current.seek(position);tail=(tail+current.read())[-4096:];position=current.tell()
            failed=re.findall(r'Simulation process \d+ terminate with status = (\d+)',tail)
            if any(int(status)!=0 for status in failed):reason=125;break
            if timeout is not None and time.monotonic()-started>timeout:reason=124;break
            time.sleep(.25)
        if reason is None:return proc.wait()
        # A failed engine can leave its peers blocked forever; terminate the
        # complete run group and preserve the original child status in run.log.
        try:os.killpg(proc.pid,signal.SIGTERM)
        except ProcessLookupError:pass
        try:proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            os.killpg(proc.pid,signal.SIGKILL);proc.wait()
        return reason

def build_command(name,args):
    cmd=['make','-j',str(args.jobs),'PROFILE='+args.profile,'AE_LOAD='+str(args.load)]
    if name=='BS':cmd.append('GPU_COUNT='+str(args.gpu_count))
    return cmd

def validate_bs(path,count,engine):
    """Require every compute round's eight stages and all worker completions."""
    groups={}
    pattern='proc_p1_t*' if engine=='legosim_v2' else 'proc_r*_p1_t*'
    for proc in path.glob(pattern):
        round_id='1' if engine=='legosim_v2' else proc.name.split('_')[1][1:]
        groups.setdefault(round_id,[]).extend(proc.glob('*.log'))
    result={};ok=bool(groups)
    for round_id,logs in groups.items():
        text='\n'.join(p.read_text(errors='replace') for p in logs)
        workers=re.findall(r'GPU worker=(\d+) complete stages=8',text)
        stages=re.findall(r'^stage=\w+ id=(\d+) .* mismatches=0$',text,re.M)
        checksums=re.findall(r'verified_stages=8/8 .*final_summary_fnv1a=(0x[0-9a-f]+) communication_mismatches=0 real_ckks_crypto=false',text)
        passed=sorted(map(int,workers))==list(range(count)) and sorted(map(int,stages))==list(range(1,9)) and len(checksums)==1
        ok=ok and passed
        result[round_id]=dict(result='PASS' if passed else 'FAIL',workers_completed=len(workers),stages_verified=len(stages),final_summary_fnv1a=checksums)
    return ok,dict(scope='abstract communication metadata/checksum/payload integrity; not real CKKS correctness',rounds=result)

def validate_pagerank_domains(path,validator,engine,config,iterations):
    """Untimed canonical assembly; validate the original whole-graph PageRank."""
    rounds=[''] if engine=='legosim_v2' else ['r1_','r2_'];messages=[]
    raw=path/'pagerank_input.bin';n=math.isqrt(raw.stat().st_size//4) if hasattr(math,'isqrt') else int(math.sqrt(raw.stat().st_size//4))
    if n*n*4!=raw.stat().st_size or n%24:raise ValueError('Invalid PageRank graph shape')
    cpu_indexes=[i for i,p in enumerate(config['phase1']) if Path(p['cmd']).name=='run-sniper']
    expected={26:2,36:12,48:24}.get(len(config['phase1']))
    if len(cpu_indexes)!=expected:raise ValueError('Unexpected localCPUowner count')
    shard=n//expected
    for round_id in rounds:
        pieces=[]
        with raw.open('rb') as input:
            for d,index in enumerate(cpu_indexes):
                proc=path/('proc_'+round_id+'p1_t'+str(index));received=(proc/'ae_INPUT.bin').read_bytes();output=(proc/'ae_OUTPUT.bin').read_bytes()
                input.seek(d*shard*n*4);expected=input.read(shard*n*4)
                if received!=expected or len(output)!=shard*4:raise ValueError('Missing, altered or misordered PageRank shard')
                pieces.append(output)
        check=path/('pagerank-reference-'+(round_id or 'single'));check.mkdir()
        (check/'ae_INPUT.bin').symlink_to(Path('..')/'pagerank_input.bin');(check/'ae_OUTPUT.bin').write_bytes(b''.join(pieces));(check/'ae_info.txt').write_text('PageRank %d %d\n'%(n,iterations))
        result=subprocess.run([str(validator),str(check)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
        text=result.stdout.decode(errors='replace');messages.append(text)
        if result.returncode:messages.append('AE_REFERENCE FAIL PageRank canonical-domain-assembly\n')
    return messages

def one(name,args):
    if args.cpu_communication!='serial' and (name!='PDE' or ENGINE!='legosim_v2' or args.profile!='ae'):
        raise ValueError('--cpu-communication batch currently requires LEGOSim v2.0 PDE --profile ae')
    config=configuration(name,args.profile,args.gpu_count,args.load,args.resnet_batch,args.cpu_communication,args.gpu_progress_period,args.moe_transport,args.moe_locality,args.resnet_layout,args.graph_placement,args.bfs_layout)
    flags=[]
    if ENGINE=='legosim_v2' and args.sync!='off':
        flags=['--sync-tree','--sync-tree-profile-window',str(args.profile_window),'--sync-tree-phase-cycles',str(args.phase_cycles),'--sync-tree-fanout',str(args.fanout if args.sync=='tree' else 4096),'--sync-tree-locality-threshold',str(args.locality_threshold)]
    cmd=[ROOT/'interchiplet/bin/interchiplet','./bench.yml']+flags
    if args.debug:cmd.append('--debug')
    if ENGINE=='legosim_v2':cmd+=['--progress-period',str(args.progress_period)]
    if name=='MoE':
        os.environ['MOE_TRANSPORT']=args.moe_transport
        os.environ['MOE_LOCALITY']=args.moe_locality
        os.environ['MOE_MICROBATCH']=str(args.moe_microbatch)
    if name=='BFS':os.environ['BFS_LAYOUT']=args.bfs_layout
    if name=='PageRank':
        os.environ['GRAPH_COMMUNITY_GPUS']=str(args.graph_community_gpus)
        os.environ['GRAPH_PLACEMENT']=args.graph_placement
        if args.profile=='ae':os.environ['GRAPH_ITERATIONS']=str(args.graph_iterations)
        else:os.environ.pop('GRAPH_ITERATIONS',None)
    if name=='BS':os.environ['BS_BROADCAST']=args.bs_broadcast
    if name=='ResNet-50':
        os.environ['RESNET_PACKET_IMAGES']=str(args.resnet_packet_images)
        os.environ['RESNET_LAYOUT']=args.resnet_layout
        os.environ['RESNET_ROUTE']=args.resnet_route
    if name=='PDE':
        os.environ['PDE_HALO_ORDER']=args.pde_halo
        os.environ['PDE_BUFFER_MODE']=args.pde_buffers
    cmd+=['--noi-workers',str(args.workers)] if ENGINE=='legosim_v2' else ['--ae-three-stage','-t','2','-e',str(args.error)]
    if ENGINE=='legosim_v2' and args.sync=='static':
        cmd=[sys.executable,ARTIFACT_ROOT/'artifact/evaluation/static_domain.py','--plan','bench.yml','--controller',ROOT/'interchiplet/bin/interchiplet','--progress-period',str(args.progress_period)]
        if args.debug:cmd.append('--debug')
    if args.dry_run:
        print(json.dumps(dict(benchmark=name,profile=args.profile,configuration=config,command=list(map(str,cmd))),indent=2));return True
    stamp=datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')+'-'+uuid.uuid4().hex[:6]
    results=ARTIFACT_ROOT/'artifact/results/benchmarks'
    if ENGINE=='legosim':results=results/'legosim'
    path=results/name/stamp
    path.mkdir(parents=True)
    (path/'bench.yml').write_text(json.dumps(config,indent=2)+'\n') # JSON is valid YAML.
    for fixture in ['mapDevice.csv','temp_data.json']:
        source=BENCH/name/fixture
        if source.exists(): shutil.copy2(str(source),str(path/fixture))
    if args.profile=='ae' and name=='MLP':
        rng=random.Random(20261202)
        inputs=[[rng.uniform(-1,1) for _ in range(13)] for _ in range(32*args.load+8)]
        labels=[]
        for row in inputs:
            label=max(range(3),key=lambda c:sum(row[c::3]))
            labels.append(label+1)
        (path/'temp_data.json').write_text(json.dumps(dict(x_train=inputs[:-8],y_train=labels[:-8],x_test=inputs[-8:],y_test=labels[-8:]),sort_keys=True)+'\n')
    if args.profile=='ae' and name=='DLRM':
        (path/'mapDevice.csv').write_text('node,device,clock rate\n0,CPU,1\n'+''.join('%d,GPU,1\n'%i for i in range(1,25)))
    sources={str(p.relative_to(ROOT)):digest(p) for p in (BENCH/name).iterdir() if p.is_file() and p.suffix in {'.cpp','.cu','.h','.cuh','.csv','.json'}}
    try: revision=subprocess.check_output(['git','rev-parse','HEAD'],cwd=str(ROOT),stderr=subprocess.DEVNULL).decode().strip()
    except (subprocess.CalledProcessError,FileNotFoundError): revision='source-archive'
    metadata=dict(benchmark=name,profile=args.profile,workload_scope='scaled repository fixture; not paper dataset/size',source_commit=revision,input_and_source_sha256=sources,configuration_sha256=digest(path/'bench.yml'),command=list(map(str,cmd)),host=os.uname()._asdict() if hasattr(os.uname(),'_asdict') else list(os.uname()),started_utc=stamp)
    metadata.update(experiment=args.experiment,ae_load=args.load,simlets=len(config['phase1']),sync_mode=args.sync,workers=args.workers,engine=ENGINE,gpu_count=args.gpu_count if name=='BS' else None,round_limit=2 if ENGINE=='legosim' else None,convergence_error=args.error if ENGINE=='legosim' else None)
    metadata['bfs_layout']=args.bfs_layout if name=='BFS' else None
    metadata['bfs_queries']=4 if name=='BFS' and args.bfs_layout=='domains' else 1 if name=='BFS' else None
    metadata['moe_microbatch']=args.moe_microbatch if name=='MoE' else None
    metadata['moe_transport']=args.moe_transport if name=='MoE' else None
    metadata['moe_locality']=args.moe_locality if name=='MoE' else None
    metadata['static_coordinator_sha256']=digest(ARTIFACT_ROOT/'artifact/evaluation/static_domain.py') if args.sync=='static' else None
    metadata['cpu_communication']=args.cpu_communication
    metadata['graph_iterations']=args.graph_iterations if name=='PageRank' and args.profile=='ae' else None
    metadata['graph_placement']=args.graph_placement if name=='PageRank' else None
    metadata['graph_community_gpus']=args.graph_community_gpus if name=='PageRank' else None
    metadata['bs_broadcast']=args.bs_broadcast if name=='BS' else None
    metadata['resnet_layout']=args.resnet_layout if name=='ResNet-50' else None
    metadata['resnet_route']=args.resnet_route if name=='ResNet-50' else None
    metadata['resnet_packet_images']=args.resnet_packet_images if name=='ResNet-50' else None
    metadata['progress_period']=args.progress_period if ENGINE=='legosim_v2' else None
    metadata['gpu_progress_period']=args.gpu_progress_period if ENGINE=='legosim_v2' else None
    gpu_runtime=ROOT/'gpgpu-sim/lib'/os.environ.get('GPGPUSIM_CONFIG','')/'libcudart.so'
    metadata['gpu_runtime_sha256']=digest(gpu_runtime) if gpu_runtime.is_file() else None
    metadata['pde_halo']=args.pde_halo if name=='PDE' else None
    metadata['pde_buffers']=args.pde_buffers if name=='PDE' else None
    metadata['batch_io_workers']=os.environ.get('LEGOSIM_V2_BATCH_IO_WORKERS','4')
    metadata['runner_sha256']=digest(Path(__file__))
    if args.profile=='ae':os.environ['POPNET_WIRE_TRACE']='0'
    metadata['network_wire_trace']=os.environ.get('POPNET_WIRE_TRACE','original-default')
    metadata['cpu_affinity']=sorted(os.sched_getaffinity(0))
    metadata['executable_sha256']={str(p['cmd']):digest(Path(p['cmd'])) for p in config['phase1']+config['phase2'] if Path(p['cmd']).is_file()}
    metadata['validator_source_sha256']=digest(BENCH/'common/validate.cpp')
    metadata['build_rules_sha256']=digest(BENCH/'common/build.mk')
    metadata['ae_parameters_sha256']=digest(BENCH/'common/ae_profile.h')
    metadata['run_input_sha256']={p.name:digest(p) for p in path.iterdir() if p.suffix in ['.csv','.json']}
    metadata['backend_patch_sha256']={p.name:digest(p) for p in (ROOT/'interchiplet/patch').glob('*.diff')}
    metadata['toolchain_environment']={key:os.environ.get(key,'') for key in ['GPGPUSIM_CONFIG','CUDA_INSTALL_PATH']}
    try: metadata['working_tree_status']=subprocess.check_output(['git','status','--porcelain'],cwd=str(ROOT),stderr=subprocess.DEVNULL).decode().splitlines()
    except (subprocess.CalledProcessError,FileNotFoundError): metadata['working_tree_status']=['source-archive']
    (path/'metadata.json').write_text(json.dumps(metadata,indent=2)+'\n')
    status=0
    if not args.skip_build:
        status=execute(build_command(name,args),BENCH/name,path/'build.log')
    if status==0 and args.profile=='ae' and name in ['PageRank','BFS']:
        input_name='pagerank_input.bin' if name=='PageRank' else 'bfs_input.bin'
        generator=Path(config['phase1'][0]['args'][1])
        if generator.is_file():
            status=execute([str(generator),'--generate-input',str(path/input_name)],path,path/'input-generation.log',60)
            if status==0:
                metadata['run_input_sha256'][input_name]=digest(path/input_name)
                metadata['input_preparation']='same seeded C++ generator before controller timing; CPU loads fixed binary input'
                metadata['input_generator_sha256']=digest(generator)
                if name=='PageRank' and args.graph_placement in ['domains','paired','halves']:
                    status=execute([str(generator),'--check-domain-input',str(path/input_name)],path,path/'input-domain-check.log',60)
                    metadata['input_domain_validation']='all rows checked natively before timer; zero cross-domain edges required'
        else:status=2
    if status==0 and args.profile=='ae' and name=='MoE' and args.moe_transport=='direct':
        generator=Path(config['phase1'][0]['args'][1])
        status=execute([str(generator),'--generate-input',str(path/'moe_input.bin')],path,path/'input-generation.log',120)
        if status==0:
            metadata['run_input_sha256']['moe_input.bin']=digest(path/'moe_input.bin')
            metadata['input_preparation']='fixed-seed token generator before timing; domains input retains full 8-expert top-2 gating'
            metadata['input_generator_sha256']=digest(generator)
    if status==0 and args.profile=='ae' and name=='ResNet-50' and args.resnet_layout=='domains':
        generator=Path(config['phase1'][0]['args'][1])
        status=execute([str(generator),'--generate-input',str(path/'resnet_input.bin'),str(args.resnet_batch or 16*args.load)],path,path/'input-generation.log',120)
        if status==0:
            metadata['run_input_sha256']['resnet_input.bin']=digest(path/'resnet_input.bin')
            metadata['input_preparation']='canonical seeded image stream before timing, sharded by lane'
            metadata['input_generator_sha256']=digest(generator)
    if status==0:
        # Record the binaries actually executed, after any requested build.
        metadata['executable_sha256']={str(p['cmd']):digest(Path(p['cmd'])) for p in config['phase1']+config['phase2'] if Path(p['cmd']).is_file()}
        metadata['controller_binary_sha256']=digest(ROOT/'interchiplet/bin/interchiplet')
        metadata['gpu_configuration_sha256']={p.name:digest(p) for p in (ROOT/'gpgpu-sim/configs/tested-cfgs'/GPU_CONFIG).glob('*') if p.is_file()}
        metadata['shared_header_sha256']={p.name:digest(p) for p in (BENCH/'common').iterdir() if p.suffix in ['.h','.cuh']}
        metadata['validator_binary_sha256']=digest(BENCH/'common/build/validate') if (BENCH/'common/build/validate').exists() else None
        (path/'metadata.json').write_text(json.dumps(metadata,indent=2)+'\n')
        missing=[p['cmd'] for p in config['phase1']+config['phase2'] if not Path(p['cmd']).is_file()]
        if missing:
            status=2;wall=0
            (path/'run.log').write_text('Missing binaries; install the selected engine and build this GPU count: '+str(missing)+'\n')
        else:
            start=time.monotonic();status=execute(cmd,path,path/'run.log',args.timeout);wall=time.monotonic()-start
    else: wall=0
    text=(path/'run.log').read_text(errors='replace') if (path/'run.log').exists() else ''
    profile={};stats={}
    for filename,d in [('sync_tree_profile.txt',profile),('noi_parallel_stats.txt',stats)]:
        if (path/filename).exists():
            for line in (path/filename).read_text().splitlines():
                fields=line.split()
                if len(fields)==2: d[fields[0]]=fields[1]
    bench=path/('noi_bench.txt' if ENGINE=='legosim_v2' else 'bench.txt')
    events=len(bench.read_text().splitlines()) if bench.exists() else 0
    ok=status==0 and 'End of Simulation' in text and events>0 and int(profile.get('late_clamped_records','0'))==0
    # Original LEGOSim reports child wait statuses but returns zero itself.
    failed_children=[int(s) for s in re.findall(r'terminate with status = (\d+)',text) if int(s)!=0]
    ok=ok and not failed_children
    numerical='not checked (completion/synchronization smoke only)'
    validation_started=time.monotonic()
    app_logs='\n'.join(p.read_text(errors='replace') for p in path.glob('proc_*p1_t*/*.log'))
    if name in ['BFS','PageRank','DLRM','MoE'] or (name in ['PDE','MLP','ResNet-50'] and args.profile=='ae'):
        validation_output=[]
        if name=='PageRank' and args.graph_placement in ['domains','paired','halves']:
            validation_output.extend(validate_pagerank_domains(path,BENCH/'common/build/validate',ENGINE,config,args.graph_iterations))
        for proc in sorted(path.glob('proc_*p1_t*')):
            if name=='PageRank' and args.graph_placement in ['domains','paired','halves']:continue
            if name=='ResNet-50':
                if not list(proc.glob('gpu.*.log')):continue
            elif not list(proc.glob('cpu.*.log')):continue
            if name=='DLRM':
                binary=BENCH/name/'build'/args.profile/'bin'/'dlrm_reference'
                if args.profile=='ae':binary=BENCH/name/'build/ae'/('load-%d'%args.load)/'bin/dlrm_reference'
                result=subprocess.run([str(binary),'0','0'],cwd=str(proc),stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
                (proc/'native-reference.log').write_bytes(result.stdout)
                try:
                    actual=(proc/'ae_OUTPUT.bin').read_bytes();reference=(proc/'ae_REFERENCE.bin').read_bytes()
                    n=len(actual)//4
                    if result.returncode or len(actual)!=len(reference) or not n:raise ValueError('Missing reference/output')
                    values=struct.unpack('<%df'%n,actual);expected=struct.unpack('<%df'%n,reference)
                    error=max(abs(x-y) for x,y in zip(values,expected))
                    passed=all(math.isfinite(x) and 0<=x<=1 for x in values) and error<1e-4
                    validation_output.append('AE_REFERENCE %s DLRM count=%d max_abs_error=%.9g\n'%('PASS' if passed else 'FAIL',n,error))
                except (OSError,ValueError,struct.error) as error:
                    validation_output.append('AE_REFERENCE FAIL DLRM %s\n'%error)
            else:
                validator=BENCH/'common/build/validate'
                if not validator.exists():raise RuntimeError('Build native validator before running references')
                result=subprocess.run([str(validator),str(proc)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
                validation_output.append(result.stdout.decode(errors='replace'))
        (path/'reference.log').write_text('\n'.join(validation_output))
        app_logs+='\n'+'\n'.join(validation_output)
    reference_checks=re.findall(r'^AE_REFERENCE (PASS|FAIL) (.+)$',app_logs,re.M)
    fingerprints=re.findall(r'^AE_(INPUT|OUTPUT) (.+)$',app_logs,re.M)
    if name in ['BFS','PageRank','DLRM','MoE'] or (name in ['PDE','MLP','ResNet-50'] and args.profile=='ae'):
        verified=bool(reference_checks) and all(state=='PASS' for state,_ in reference_checks)
        ok=ok and verified
        numerical='PASS serial CPU reference in every completed compute round' if verified else 'FAIL/missing serial CPU reference'
    if name=='matmul':
        verified=any('PASS matmul:' in p.read_text(errors='replace') for p in path.glob('proc_*p1_t*/cpu.*.log'))
        ok=ok and verified;numerical='PASS CPU reference' if verified else 'FAIL'
    if name=='ResNet-50' and args.profile=='ae':
        checks=re.findall(r'^AE_INVARIANTS (PASS|FAIL) ResNet (.+)$',app_logs,re.M)
        verified=bool(checks) and all(state=='PASS' for state,_ in checks) and bool(reference_checks) and all(state=='PASS' for state,_ in reference_checks)
        ok=ok and verified
        numerical='PASS native references for conv/BN/ReLU/residual blocks plus nonzero output invariants; reduced four-stage model' if verified else 'FAIL/missing ResNet invariants'
    communication=None
    if name=='BS':
        verified,communication=validate_bs(path,args.gpu_count,ENGINE)
        ok=ok and verified
        numerical='not applicable: supplied BS models communication, not real CKKS arithmetic'
    summary=dict(validation_wall_seconds=time.monotonic()-validation_started,reference_checks=reference_checks,fingerprints=fingerprints,result='PASS' if ok else 'FAIL',engine=ENGINE,exit_status=status,failed_child_wait_statuses=failed_children,wall_seconds=wall,events=events,numerical_validation=numerical,communication_validation=communication,tree=profile,network=stats)
    if ENGINE=='legosim':summary['timing_converged']='Quit simulation because simulation cycle has converged.' in text
    if ENGINE=='legosim':
        summary['timing_protocol']='fixed compute1,network1,compute2; convergence informational'
        summary['stages']=[dict(kind=k,round=int(r),wall_seconds=int(ns)/1e9) for k,r,ns in re.findall(r'AE_STAGE (compute|network) (\d+) elapsed_ns (\d+)',text)]
        complete=[(s['kind'],s['round']) for s in summary['stages']]==[('compute',1),('network',1),('compute',2)]
        ok=ok and complete;summary['result']='PASS' if ok else 'FAIL'
        summary['timing_converged']='AE_THREE_STAGE complete compute_rounds=2 network_rounds=1 converged=true' in text
    summary['comparison_eligible']=ok and not(name=='PageRank' and args.profile=='ae' and args.graph_iterations!=30)
    if name=='PageRank' and args.profile=='ae' and args.graph_iterations!=30:summary['exclusion_reason']='Functionality-only PageRank iteration count; formal AE requires30'
    (path/'summary.json').write_text(json.dumps(summary,indent=2)+'\n')
    print('%s %s %s (%.3fs)'%(summary['result'],name,path,wall),flush=True)
    return ok

def main():
    global ROOT,BENCH,ENGINE
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--engine',choices=['legosim_v2','legosim'],default='legosim_v2')
    parser.add_argument('--benchmark',choices=PAPER+['matmul','BS'])
    parser.add_argument('--all',action='store_true',help='Run eight paper-related fixtures, including abstract BS, plus matmul')
    parser.add_argument('--gpu-count',type=int,default=4,help='BS only: compile and launch the same 1..32 GPU workers')
    parser.add_argument('--rounds',type=int,default=2,help='LEGOSim AE uses exactly two compute rounds and one network pass')
    parser.add_argument('--error',type=float,default=.005,help='LEGOSim only: original convergence tolerance')
    parser.add_argument('--list',action='store_true')
    parser.add_argument('--profile',choices=['smoke','legacy','ae'],default='smoke',help='Select small checks, repository settings or AE application settings')
    parser.add_argument('--moe-microbatch',type=int,default=0,help='Direct MoE tokens per GPU per streaming wave;0 uses the whole local chunk')
    parser.add_argument('--moe-transport',choices=['dram','direct'],default='dram')
    parser.add_argument('--moe-locality',choices=['global','domains'],default='global')
    parser.add_argument('--resnet-layout',choices=['shared','domains'],default='shared')
    parser.add_argument('--resnet-route',choices=['relay','direct'],default='relay')
    parser.add_argument('--resnet-batch',type=int,default=0,help='AE ResNet images per lane (0 uses16*load)')
    parser.add_argument('--load',type=int,default=1,help='AE profile workload multiplier (1..64); both engines must match')
    parser.add_argument('--experiment',default='',help='Label stored in each result metadata')
    parser.add_argument('--debug',action='store_true',help='Diagnostic controller logs; avoid in timed comparisons')
    parser.add_argument('--cpu-communication',choices=['serial','batch'],default='serial',help='LEGOSim v2.0 PDE AE CPU scatter/gather: sequential or concurrent requests')
    parser.add_argument('--sync',choices=['tree','flat','off','static'],default='tree')
    parser.add_argument('--workers',type=int,default=None)
    parser.add_argument('--progress-period',type=int,default=5000,help='LEGOSim v2.0 only: default simlet progress interval')
    parser.add_argument('--gpu-progress-period',type=int,help='LEGOSim v2.0 only: override GPU intervals while retaining the CPU default')
    parser.add_argument('--graph-iterations',type=int,default=30,help='PageRank updates (1..30); use30 for the AE comparison')
    parser.add_argument('--bfs-layout',choices=['global','domains'],default='global',help='domains batches4single-source BFS queries on disconnected components')
    parser.add_argument('--graph-placement',choices=['row','snake','domains','paired','halves'],default='row',help='PageRank logical vertex-partition placement on the same Mesh')
    parser.add_argument('--graph-community-gpus',type=int,default=2,help='PageRank GPUs per fixed-seed input graph community; must divide GPU count')
    parser.add_argument('--bs-broadcast',choices=['serial','tree'],default='serial',help='BS stage payload distribution on the same Mesh')
    parser.add_argument('--resnet-packet-images',type=int,default=1,help='ResNet images per pipeline message (1..16); arithmetic unchanged')
    parser.add_argument('--pde-halo',choices=['legacy','colored'],default='legacy',help='PDE: sequential neighbors or edge-colored exchange')
    parser.add_argument('--pde-buffers',choices=['legacy','swap'],default='legacy',help='PDE: copy grids or swap Jacobi buffers; both keep the same stencil')
    parser.add_argument('--profile-window',type=int,default=40000)
    parser.add_argument('--phase-cycles',type=int,default=400000)
    parser.add_argument('--fanout',type=int,default=2)
    parser.add_argument('--locality-threshold',type=float,default=.5)
    parser.add_argument('--jobs',type=int,default=4)
    parser.add_argument('--repeat',type=int,default=1)
    parser.add_argument('--timeout',type=int,default=600)
    parser.add_argument('--skip-build',action='store_true')
    parser.add_argument('--build-only',action='store_true')
    parser.add_argument('--dry-run',action='store_true')
    args=parser.parse_args()
    if args.workers is None:args.workers=1 if args.sync=='static' else 4
    ENGINE=args.engine
    ROOT=ARTIFACT_ROOT if ENGINE=='legosim_v2' else ARTIFACT_ROOT/'baselines/legosim'
    BENCH=ROOT/'benchmark'
    if args.list:
        for name in PAPER+['matmul']: print(name+' available (scaled fixture)')
        return 0
    if not 1<=args.progress_period<=1000000 or (args.gpu_progress_period is not None and not 1<=args.gpu_progress_period<=1000000):parser.error('Progress period must be 1..1000000')
    if args.engine=='legosim' and (args.progress_period!=5000 or args.gpu_progress_period is not None):parser.error('Progress period applies only to LEGOSim v2.0')
    if not 0<=args.moe_microbatch<=4096:parser.error('MoE microbatch must be0..4096')
    if args.moe_microbatch and args.moe_transport!='direct':parser.error('MoE microbatch requires direct transport')
    if args.moe_transport=='direct' and args.profile!='ae':parser.error('MoE direct transport currently requires AE profile')
    if args.resnet_layout=='domains' and args.profile!='ae':parser.error('ResNet domains requires AE profile')
    if args.sync=='static' and args.workers!=1:parser.error('Static mode uses one network scheduler per leaf; set --workers 1')
    if args.moe_locality=='domains' and (args.moe_transport!='direct' or args.profile!='ae'):
        parser.error('MoE domains requires direct transport and AE profile')
    if args.sync=='static' and not ((args.benchmark=='MoE' and args.moe_locality=='domains') or (args.benchmark=='ResNet-50' and args.resnet_layout=='domains' and args.profile=='ae') or (args.benchmark=='PageRank' and args.graph_placement in ['domains','paired','halves'] and args.profile=='ae') or (args.benchmark=='BFS' and args.bfs_layout=='domains' and args.profile=='ae')):
        parser.error('static network mode requires MoE or ResNet resource-disjoint domains')
    if not 1<=args.graph_iterations<=30:parser.error('PageRank iterations must be1..30')
    if args.bfs_layout=='domains' and args.profile!='ae':parser.error('BFS domains requires AE')
    if args.graph_placement in ['domains','paired','halves'] and (args.profile!='ae' or args.graph_community_gpus!=(12 if args.graph_placement=='halves' else 2)):parser.error('PageRank local layout requires AE and matching community size')
    if not 2<=args.graph_community_gpus<=24:parser.error('Graph community size must be 2..24')
    if not 1<=args.resnet_packet_images<=16:parser.error('ResNet packet images must be1..16')
    if args.resnet_batch<0:parser.error('ResNet batch must be nonnegative')
    if not 1<=args.load<=64:parser.error('AE load must be 1..64')
    if args.engine=='legosim' and args.rounds!=2:parser.error('LEGOSim AE timing requires exactly two compute rounds and one network pass')
    if args.cpu_communication=='batch' and (args.engine!='legosim_v2' or args.profile!='ae' or args.benchmark!='PDE' or args.all):
        parser.error('--cpu-communication batch currently requires --engine legosim_v2 --benchmark PDE --profile ae')
    if not 1<=args.gpu_count<=32 or args.rounds<1 or not 0<args.error<=1:parser.error('Invalid BS GPU count or LEGOSim round/error setting')
    if not(0<=args.workers<=256) or min(args.jobs,args.repeat,args.timeout,args.profile_window,args.phase_cycles,args.fanout)<=0: parser.error('Invalid positive count or workers outside 0..256')
    if args.profile_window>args.phase_cycles or not 0<=args.locality_threshold<=1: parser.error('Invalid profile window or locality threshold')
    names=PAPER+['matmul'] if args.all else [args.benchmark or 'matmul']
    ok=True
    for name in names:
        if args.build_only:
            cmd=build_command(name,args)
            if args.dry_run: print('cd %s && %s'%(BENCH/name,' '.join(cmd)));continue
            status=subprocess.call(cmd,cwd=str(BENCH/name));ok=(status==0) and ok;continue
        for _ in range(args.repeat): ok=one(name,args) and ok
    return 0 if ok else 1

if __name__=='__main__':
    try: sys.exit(main())
    except (RuntimeError,OSError) as error: print(str(error),file=sys.stderr);sys.exit(1)
