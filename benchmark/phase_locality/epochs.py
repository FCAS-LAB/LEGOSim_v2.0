"""Quiescent-epoch execution using actual controllers and independent popnet clocks.

Application barriers drain every packet before a partition changes. Unknown or
cross-leaf traffic uses one shared network until the next observed profile can
establish exclusive rectangles. There is no simulated time estimator or rollback.
"""
import collections,hashlib,json,os,re,signal,subprocess,time
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2];BENCH=Path(__file__).resolve().parent

def traffic(a):
    result=[];pairs=[[(0,1),(2,3)],[(0,2),(1,3)],[(0,3),(1,2)]]
    for phase in range(a.phases):
        groups=([[4*(2*x)+2*y,4*(2*x)+2*y+1,4*(2*x+1)+2*y,4*(2*x+1)+2*y+1]for x in range(2)for y in range(2)]if phase%2==0 else[list(range(4*x,4*x+4))for x in range(4)])
        for r in range(a.rounds):
            for direction in range(2):
                for group in groups:
                    for i,j in pairs[(r//a.matching_rounds)%3]:
                        src,dst=group[i],group[j]
                        if direction:src,dst=dst,src
                        t=phase*a.app_phase_cycles+100+r*(a.app_phase_cycles//a.rounds)+direction*(a.app_phase_cycles//a.rounds//3)
                        result.append((t,src,dst,min(a.bytes,a.warmup_bytes)if r<a.warmup_rounds else a.bytes))
    return sorted(result)

def rectangles(profile):
    text=profile.read_text();nodes=text.split('[nodes]\n')[-1].splitlines();groups=[]
    for line in nodes:
        words=line.split()
        if not words or words[0]!='gm':continue
        members=[tuple(map(int,v.split(',')))for v in words[words.index('members')+1:]]
        if not 1<len(members)<=4:continue
        xs,ys=zip(*members);groups.append(dict(routers=[min(xs),min(ys),max(xs),max(ys)],members=members))
    owned={}
    for i,g in enumerate(groups):
        x0,y0,x1,y1=g['routers']
        for x in range(x0,x1+1):
            for y in range(y0,y1+1):
                if (x,y)in owned:return []
                owned[x,y]=i
    if len(groups)<2 or len({v for g in groups for v in g['members']})!=16:return []
    return groups

def fits(groups,ops):
    membership={4*x+y:i for i,g in enumerate(groups)for x,y in g['members']}
    return bool(groups)and all(membership.get(src)==membership.get(dst)for t,src,dst,size in ops)

def segment(a,folder,ops,clocks,end,groups):
    folder.mkdir()
    opfile=folder/'operations.txt';opfile.write_text(''.join('%d %d %d %d\n'%r for r in ops))
    membership={4*x+y:i for i,g in enumerate(groups)for x,y in g['members']}
    phase=[]
    for rank in range(16):
        p=dict(cmd=str(BENCH/'bin/segment'),args=list(map(str,[rank,opfile,clocks[rank],end])),log='node.%d.log'%rank,is_to_stdout=False,clock_rate=1)
        if groups:p.update(chiplet=[rank//4,rank%4],domain=membership[rank])
        phase.append(p)
    net=dict(cmd=str(ROOT/'popnet_chiplet/build/popnet'),args=['-A','4','-c','2','-V','3','-B','12','-O','12','-F','4','-L','1000','-T','1000000000','-r','1','-R','0','-I','../noi_bench.txt','-D','../noi_trace.txt','-P'],log='popnet.log',is_to_stdout=False,clock_rate=1,is_noi=True)
    if a.network_cpus and not groups:
        net['args']=['--cpu-list',a.network_cpus.split(',')[0],net['cmd']]+net['args'];net['cmd']='/usr/bin/taskset'
    plan=dict(phase1=phase,phase2=[net]);controller=str(ROOT/'interchiplet/bin/interchiplet')
    # The shared reference uses the same known-member GM path as each leaf.
    # Communication profiling belongs to this coordinator, not a second implicit
    # controller profiling window with unrelated default parameters.
    (folder/'members.txt').write_text(''.join('%d %d %d\n'%(rank,rank//4,rank%4)for rank in range(16)))
    command=[controller,'bench.yml','--sync-tree','--sync-tree-static-leaf','members.txt','--noi-workers','1']
    if groups:
        plan['static_domains']=[dict(routers=g['routers'])for g in groups]
        command=['python3',str(ROOT/'artifact/evaluation/static_domain.py'),'--plan','bench.yml','--controller',controller]
    if a.control_cpus:command=['/usr/bin/taskset','--cpu-list',a.control_cpus]+command
    (folder/'bench.yml').write_text(json.dumps(plan,indent=2)+'\n')
    for name in ['noi_bench.txt','noi_trace.txt']:(folder/name).write_text('')
    start=time.monotonic()
    environment=dict(os.environ,SIMULATOR_ROOT=str(ROOT),POPNET_WIRE_TRACE='0',LEGOSIM_V2_NOI_CANONICAL_EVENTS='1',LEGOSIM_V2_BRIDGE_CLOEXEC='1')
    environment.pop('LEGOSIM_V2_STATIC_NETWORK_CPUS',None)
    if a.network_cpus:environment['LEGOSIM_V2_STATIC_NETWORK_CPUS']=a.network_cpus
    with(folder/'run.log').open('w')as log:
        process=subprocess.Popen(command,cwd=str(folder),env=environment,stdout=log,stderr=subprocess.STDOUT,start_new_session=True)
        try:code=process.wait(timeout=a.timeout)
        except subprocess.TimeoutExpired:os.killpg(process.pid,signal.SIGKILL);process.wait();raise RuntimeError('Epoch timeout: '+str(folder))
    elapsed=time.monotonic()-start;text=(folder/'run.log').read_text(errors='replace')
    if code or 'End of Simulation'not in text:raise RuntimeError('Epoch failed: '+str(folder))
    packets=(folder/'noi_bench.txt').read_text().splitlines()
    files=list(folder.glob('domain-*/noi_trace.txt'))if groups else[folder/'noi_trace.txt']
    delivered=[line for p in files for line in p.read_text().splitlines()]
    expected=collections.Counter((src//4,src%4,dst//4,dst%4,(size+63)//64+1)for t,src,dst,size in ops)
    actual=collections.Counter(tuple(int(line.split()[i])for i in [2,3,4,5,6])for line in packets)
    if len(packets)!=len(ops)or actual!=expected or len(delivered)!=2*len(ops):raise RuntimeError('Lost, duplicated or wrong-sized epoch traffic: '+str(folder))
    packet_keys=collections.Counter(tuple(line.split()[i]for i in [0,2,3,4,5,6])for line in packets)
    trace_keys=collections.Counter(tuple(line.split()[i]for i in [0,1,2,3,4,6])for line in delivered)
    if trace_keys!=collections.Counter({k:2*v for k,v in packet_keys.items()}):raise RuntimeError('Completion identity mismatch')
    profiles=list(folder.glob('domain-*/sync_tree_profile.txt'))if groups else[folder/'sync_tree_profile.txt']
    if any(not re.search(r'^late_clamped_records 0$',p.read_text(),re.M)for p in profiles):raise RuntimeError('Late-clamped epoch')
    for p in folder.glob('proc_p1_t*/*.log'):
        for rank,cycle in re.findall(r'SEGMENT_END (\d+) (\d+)',p.read_text(errors='replace')):clocks[int(rank)]=int(cycle)
    if min(clocks)<end:raise RuntimeError('Epoch did not reach drained application barrier')
    # A quiescent network reconfiguration is a global target-time barrier.
    # Recreated NoIs cannot restart before any previous packet completed.
    barrier=max(clocks)
    clocks[:]=[barrier]*16
    return dict(wall_seconds=elapsed,domains=len(groups)or 1,events=len(ops),deliveries=len(delivered),end_cycle=end,drained_cycle=barrier,path=str(folder),completion_trace=delivered),packets

def run(a,window,period,workers,repeat,base):
    if workers!=1:raise ValueError('Quiescent domains require --workers 1 (one independent popnet per leaf)')
    folder=base/('w%d-p%d-workers%d-r%d'%(window,period,workers,repeat));folder.mkdir()
    all_ops=traffic(a);total=a.phases*a.app_phase_cycles
    profile_ends={start+window:start for start in range(0,total,period)if start+window<=total}
    boundaries=sorted(set([0,total]+list(range(a.app_phase_cycles,total,a.app_phase_cycles))+list(profile_ends)))
    clocks=[0]*16;groups=[];fallback=True;segments=[];observed=[];decisions=[]
    start_time=time.monotonic()
    index=0
    while index<len(boundaries)-1:
        begin,end=boundaries[index:index+2]
        application_end=min(total,((begin//a.app_phase_cycles)+1)*a.app_phase_cycles)
        pending=[op for op in all_ops if begin<=op[0]<application_end]
        # Validate the newly released application's routes BEFORE extending the
        # epoch. A new locality phase must not postpone its profiling boundary.
        # At a drained barrier an old exclusive map can be reused if all current
        # requests fit it; cross-domain batches always run in the shared NoI.
        fallback=not fits(groups,pending)
        if not fallback:
            end=application_end
        index=boundaries.index(end)
        ops=[op for op in all_ops if begin<=op[0]<end]
        active=groups if not fallback and not a.force_shared else[]
        if ops:
            row,packets=segment(a,folder/('epoch-%d-%d'%(begin,end)),ops,clocks,end,active);segments.append(row);observed+=packets
        else:clocks=[max(t,end)for t in clocks]
        for profile_end in sorted(v for v in profile_ends if begin<v<=end):
            origin=profile_ends[profile_end]
            sample=[line for line in observed if origin<=int(line.split()[0])<profile_end]
            samplefile=folder/('profile-%d.txt'%origin);samplefile.write_text('\n'.join(sample)+'\n')
            if not sample:
                decisions.append(dict(start=origin,end=profile_end,installed_at_drained_boundary=end,observed_packets=0,exclusive_domains=len(groups),action='no_samples_keep_tree'))
                continue
            output=folder/('tree-%d.txt'%origin)
            subprocess.run([str(BENCH/'bin/profile'),str(samplefile),str(output),str(origin),str(a.locality_threshold)],check=True,stdout=subprocess.DEVNULL)
            groups=rectangles(output);fallback=not bool(groups)
            decisions.append(dict(start=origin,end=profile_end,installed_at_drained_boundary=end,observed_packets=len(sample),exclusive_domains=len(groups)))
    elapsed=time.monotonic()-start_time
    events=sum(r['events']for r in segments)
    completions=sorted(line for r in segments for line in r.pop('completion_trace'))
    checks=dict(exact_packet_count=events==len(all_ops),exact_delivery_count=sum(r['deliveries']for r in segments)==2*len(all_ops),drained_boundaries=min(clocks)>=total,nominal_phase_boundaries_met=all(r['drained_cycle']==r['end_cycle']for r in segments))
    row=dict(profile_window=window,phase_cycles=period,workers=workers,repeat=repeat,wall_seconds=elapsed,result='PASS'if all(checks.values())else'FAIL',checks=checks,events=events,deliveries=2*events,target_cycles=max(clocks),execution='quiescent',event_order='canonical',bridge_cloexec=True,cpu_layout=dict(network_cpus=a.network_cpus,control_cpus=a.control_cpus),force_shared=a.force_shared,completion_trace_sha256=hashlib.sha256(('\n'.join(completions)+'\n').encode()).hexdigest(),segments=segments,profiles=decisions,independent_network_seconds=sum(r['wall_seconds']for r in segments if r['domains']>1),shared_network_seconds=sum(r['wall_seconds']for r in segments if r['domains']==1),cpu_affinity=sorted(os.sched_getaffinity(0)),path=str(folder),traffic_sha256=hashlib.sha256(json.dumps(all_ops).encode()).hexdigest(),application=dict(phases=a.phases,rounds=a.rounds,phase_cycles=a.app_phase_cycles,bytes=a.bytes,warmup_rounds=a.warmup_rounds,warmup_bytes=a.warmup_bytes),source_sha256={p.name:hashlib.sha256(p.read_bytes()).hexdigest()for p in [BENCH/'epochs.py',BENCH/'run.py',BENCH/'segment.cpp',BENCH/'profile.cpp']})
    (folder/'summary.json').write_text(json.dumps(row,indent=2)+'\n');print('%s window=%d period=%d workers=%d %.3fs epochs=%d'%(row['result'],window,period,workers,elapsed,len(segments)),flush=True);return row
