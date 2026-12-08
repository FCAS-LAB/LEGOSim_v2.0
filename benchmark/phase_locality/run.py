#!/usr/bin/env python3
"""VI-E3: real controller+popnet timings for alternating locality, no time estimator."""
import argparse,collections,csv,random,resource,datetime,hashlib,json,os,re,signal,subprocess,time,statistics
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2];BENCH=Path(__file__).resolve().parent

def run(args,window,period,workers,repeat,base):
    folder=base/('w%d-p%d-workers%d-r%d'%(window,period,workers,repeat));folder.mkdir()
    # The source YAML is JSON-compatible after native generation here.
    net=dict(cmd=str(ROOT/'popnet_chiplet/build/popnet'),args=['-A','4','-c','2','-V','3','-B','12','-O','12','-F','4','-L','1000','-T','100000000','-r','1','-R','0','-I','../noi_bench.txt','-D','../noi_trace.txt','-P'],log='popnet.log',is_to_stdout=False,clock_rate=1,is_noi=True)
    phase=[dict(cmd=str(BENCH/'bin/phase_locality'),args=[str(x),str(y)],log='node.%d.%d.log'%(x,y),is_to_stdout=False,clock_rate=1)for x in range(4)for y in range(4)]
    (folder/'bench.yml').write_text(json.dumps(dict(phase1=phase,phase2=[net]),indent=2)+'\n')
    env=dict(os.environ,SIMULATOR_ROOT=str(ROOT),PHASE_LOCALITY_PHASES=str(args.phases),PHASE_LOCALITY_ROUNDS=str(args.rounds),PHASE_LOCALITY_APP_PHASE_CYCLES=str(args.app_phase_cycles),PHASE_LOCALITY_BYTES=str(args.bytes),PHASE_LOCALITY_ROUND_SPACING=str(args.app_phase_cycles//args.rounds),PHASE_LOCALITY_MATCHING_ROUNDS=str(args.matching_rounds),POPNET_WIRE_TRACE='0')
    # Normal shutdown and the normal GM heartbeat, never skip stop to obtain stats.
    env.pop('INTERCHIPLET_SKIP_GM_STOP',None);env.pop('INTERCHIPLET_GM_HEARTBEAT_MS',None)
    cmd=[str(ROOT/'interchiplet/bin/interchiplet'),'bench.yml','--sync-tree','--sync-tree-fanout','4','--sync-tree-profile-window',str(window),'--sync-tree-phase-cycles',str(period),'--sync-tree-locality-threshold',str(args.locality_threshold),'--noi-workers',str(workers)]
    before_cpu=resource.getrusage(resource.RUSAGE_CHILDREN)
    start=time.monotonic();code=None
    with(folder/'run.log').open('w')as log:
        process=subprocess.Popen(cmd,cwd=str(folder),env=env,stdout=log,stderr=subprocess.STDOUT,start_new_session=True)
        try:code=process.wait(timeout=args.timeout)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid,signal.SIGKILL);process.wait()
    elapsed=time.monotonic()-start
    after_cpu=resource.getrusage(resource.RUSAGE_CHILDREN)
    def stats(name):
        p=folder/name
        return dict(line.split()for line in p.read_text().splitlines()if len(line.split())==2)if p.exists()else{}
    tree=stats('sync_tree_profile.txt');network=stats('noi_parallel_stats.txt');path=folder/'noi_bench.txt'
    packets=path.read_text().splitlines()if path.exists()else[];expected=args.phases*args.rounds*16
    trace=folder/'noi_trace.txt';delivered=trace.read_text().splitlines()if trace.exists()else[]
    text=(folder/'run.log').read_text(errors='replace');cycles=re.findall(r'Benchmark elapses (\d+) cycle',text)
    checks=dict(exit_success=code==0,finished='End of Simulation' in text,child_success=not any(int(s)for s in re.findall(r'terminate with status = (\d+)',text)),exact_packet_count=len(packets)==expected,exact_delivery_count=len(delivered)==2*expected,exact_packet_identity=collections.Counter(tuple(line.split()[i]for i in [0,1,2,3,4,6])for line in delivered)==collections.Counter({k:2*v for k,v in collections.Counter(tuple(line.split()[i]for i in [0,2,3,4,5,6])for line in packets).items()}),no_late_clamp=tree.get('late_clamped_records')=='0')
    row=dict(profile_window=window,phase_cycles=period,workers=workers,repeat=repeat,wall_seconds=elapsed,result='PASS'if all(checks.values())else'FAIL',checks=checks,events=len(packets),deliveries=len(delivered),target_cycles=int(cycles[-1])if cycles else None,tree=tree,network=network,path=str(folder),command=cmd,application=dict(phases=args.phases,rounds=args.rounds,phase_cycles=args.app_phase_cycles,bytes=args.bytes,matching_rounds=args.matching_rounds),source_sha256=hashlib.sha256((BENCH/'phase_locality.cpp').read_bytes()).hexdigest())
    row.update(cpu_user_seconds=after_cpu.ru_utime-before_cpu.ru_utime,cpu_system_seconds=after_cpu.ru_stime-before_cpu.ru_stime,cpu_affinity=sorted(os.sched_getaffinity(0)),controller_sha256=hashlib.sha256((ROOT/'interchiplet/bin/interchiplet').read_bytes()).hexdigest(),popnet_sha256=hashlib.sha256((ROOT/'popnet_chiplet/build/popnet').read_bytes()).hexdigest())
    (folder/'summary.json').write_text(json.dumps(row,indent=2)+'\n');print('%s window=%d period=%d workers=%d %.3fs'%(row['result'],window,period,workers,elapsed),flush=True);return row

def compare_reference(rows, base):
    """Format measured medians; paper values never enter simulation execution."""
    reference=ROOT/'artifact/evaluation/sensitivity_target.csv'
    with reference.open(newline='') as stream:
        targets=list(csv.DictReader(stream))
    result=[]
    for workers in sorted({r['workers']for r in rows}):
        medians={}
        for key in {(r['profile_window'],r['phase_cycles'])for r in rows if r['workers']==workers}:
            chosen=[r for r in rows if r['workers']==workers and (r['profile_window'],r['phase_cycles'])==key]
            if all(r['result']=='PASS'for r in chosen):
                medians[key]=statistics.median(r['wall_seconds']for r in chosen)
        for target in targets:
            key=(int(target['profile_window_cycles']),int(target['rebuild_period_cycles']))
            baseline=(int(target['reference_profile_window_cycles']),int(target['reference_rebuild_period_cycles']))
            if key not in medians or baseline not in medians:continue
            series=[medians[k]for k in medians if (k[1]==400000 if target['sweep']=='profile_window' else k[0]==80000)]
            ratio=medians[key]/medians[baseline]
            paper=float(target['runtime_relative_to_reference_setting'])
            result.append(dict(sweep=target['sweep'],profile_window_cycles=key[0],rebuild_period_cycles=key[1],workers=workers,median_wall_seconds=medians[key],measured_relative_runtime=ratio,paper_relative_runtime=paper,difference_percent=100*(ratio/paper-1),figure_normalized_runtime=medians[key]/max(series)))
    (base/'comparison.json').write_text(json.dumps(result,indent=2)+'\n')
    if result:
        with (base/'comparison.csv').open('w',newline='') as stream:
            writer=csv.DictWriter(stream,fieldnames=list(result[0]));writer.writeheader()
            writer.writerows({k:format(v,'.2f')if isinstance(v,float)else v for k,v in row.items()}for row in result)

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--network-cpus',help='Comma-separated logical CPUs for popnet processes');p.add_argument('--control-cpus',help='Comma-separated logical CPUs for controllers and native simlets');p.add_argument('--force-shared',action='store_true',help='Use the same drained-epoch schedule with one physical network for validation');p.add_argument('--execution',choices=['shared','quiescent'],default='quiescent');p.add_argument('--sweep',action='store_true');p.add_argument('--profile-window',type=int,default=40000);p.add_argument('--phase-cycles',type=int,default=400000);p.add_argument('--workers',type=int,nargs='+',default=[1]);p.add_argument('--repeat',type=int,default=1);p.add_argument('--phases',type=int,default=40);p.add_argument('--rounds',type=int,default=40);p.add_argument('--app-phase-cycles',type=int,default=400000);p.add_argument('--bytes',type=int,default=65536);p.add_argument('--warmup-rounds',type=int,default=4);p.add_argument('--warmup-bytes',type=int,default=4096);p.add_argument('--matching-rounds',type=int,default=1);p.add_argument('--locality-threshold',type=float,default=.95);p.add_argument('--timeout',type=int,default=180);p.add_argument('--output',type=Path);a=p.parse_args()
    for name in ['network_cpus','control_cpus']:
        value=getattr(a,name)
        if value:
            try:cpus=[int(v)for v in value.split(',')]
            except ValueError:p.error('CPU lists must be comma-separated integers')
            if not cpus or not set(cpus).issubset(os.sched_getaffinity(0)):p.error('CPU list is outside the available affinity mask')
            if a.execution!='quiescent':p.error('Explicit per-process CPU layout requires quiescent execution')
    if a.warmup_rounds<0 or a.warmup_bytes<1:p.error('warmup rounds must be nonnegative and warmup bytes positive')
    if a.execution=='quiescent' and a.workers!=[1]:p.error('Quiescent mode uses one independent popnet per domain; set --workers 1')
    if a.app_phase_cycles<a.rounds:p.error('round count exceeds available target cycles')
    if min(a.profile_window,a.phase_cycles,a.repeat,a.phases,a.rounds,a.app_phase_cycles,a.bytes,a.matching_rounds,a.timeout)<1 or min(a.workers)<1:p.error('positive parameters required')
    base=a.output or ROOT/'artifact/results/phase_locality'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ');base=base.resolve();base.mkdir(parents=True,exist_ok=False)
    (base/'experiment.json').write_text(json.dumps(dict(parameters=vars(a),static_coordinator_sha256=hashlib.sha256((ROOT/'artifact/evaluation/static_domain.py').read_bytes()).hexdigest(),cpu_affinity=sorted(os.sched_getaffinity(0)),source_sha256={p.name:hashlib.sha256(p.read_bytes()).hexdigest()for p in Path(__file__).parent.glob('*')if p.suffix in ['.py','.cpp']},controller_sha256=hashlib.sha256((ROOT/'interchiplet/bin/interchiplet').read_bytes()).hexdigest(),popnet_sha256=hashlib.sha256((ROOT/'popnet_chiplet/build/popnet').read_bytes()).hexdigest()),default=str,indent=2)+'\n')
    cases=[(a.profile_window,a.phase_cycles)]if not a.sweep else list(dict.fromkeys([(w,400000)for w in [10000,20000,40000,80000,160000]]+[(80000,d)for d in [100000,200000,400000,800000,1600000]]))
    rows=[]
    rng=random.Random(20261207)
    for workers in a.workers:
        for rep in range(a.repeat):
            schedule=list(cases)
            if a.repeat>1:rng.shuffle(schedule)
            for window,period in schedule:
                
                implementation=run
                if a.execution=='quiescent':
                    from epochs import run as implementation
                rows.append(implementation(a,window,period,workers,rep,base));(base/'summary.json').write_text(json.dumps(rows,indent=2)+'\n')
    with(base/'summary.csv').open('w')as f:
        keys=['profile_window','phase_cycles','workers','repeat','wall_seconds','result','events','deliveries','target_cycles'];w=csv.DictWriter(f,fieldnames=keys);w.writeheader();w.writerows({k:r[k]for k in keys}for r in rows)
    compare_reference(rows,base)
    print(base);return int(any(r['result']!='PASS'for r in rows))
if __name__=='__main__':raise SystemExit(main())
