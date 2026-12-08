#!/usr/bin/env python3
"""Experimental static root GM for resource-disjoint, point-to-point Mesh leaves.

Each leaf uses the existing LEGOSim v2.0 controller/GM and a separate popnet event queue
and clock. Rectangles include routers/VCs as well as links. Cross-leaf traffic
is rejected, never simulated against duplicated shared resources. This restricted
mode has no cross-domain exchange or shared-memory model.
"""
import argparse,hashlib,json,os,re,signal,subprocess,time
from pathlib import Path


def validate(plan):
    groups=plan.get('static_domains',[])
    if any(p.get('is_shared_mem') for p in plan['phase1']+plan['phase2']):raise ValueError('shared memory is unsupported')
    if len(groups)<2:raise ValueError('at least two declared domains required')
    ownership={};members={};mesh=None
    if len(plan['phase2'])!=1:raise ValueError('exactly one network template required')
    net=plan['phase2'][0];args=net['args']
    if not net.get('is_noi') or '-P' not in args:raise ValueError('LEGOSim v2.0 popnet template required')
    def option(key):return args[args.index(key)+1]
    if option('-R')!='0' or option('-c')!='2':raise ValueError('only fixed XY 2-D Mesh supported')
    mesh=int(option('-A'))
    for i,g in enumerate(groups):
        x0,y0,x1,y1=g['routers']
        if not(0<=x0<=x1<mesh and 0<=y0<=y1<mesh):raise ValueError('invalid router rectangle')
        for x in range(x0,x1+1):
            for y in range(y0,y1+1):
                if (x,y) in ownership:raise ValueError('domains share a physical router/VC')
                ownership[x,y]=i
    for i,p in enumerate(plan['phase1']):
        xy=tuple(p['chiplet']);domain=p['domain']
        if len(xy)!=2 or not all(isinstance(v,int) for v in xy) or not isinstance(domain,int):raise ValueError('integer 2-D chiplet and domain required')
        if p.get('is_shared_mem') or xy in members or ownership.get(xy)!=domain:raise ValueError('invalid chiplet/domain assignment')
        members[xy]=i
    if set(p['domain'] for p in plan['phase1'])!=set(range(len(groups))):raise ValueError('empty or unknown domain')
    # A rectangle is convex under fixed XY routing; any route between two
    # of its endpoints stays in its exclusive routers and directional links.
    return groups


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--plan',type=Path,required=True);ap.add_argument('--controller',required=True)
    ap.add_argument('--progress-period',type=int,default=5000);ap.add_argument('--debug',action='store_true')
    a=ap.parse_args();plan=json.loads(a.plan.read_text());groups=validate(plan)
    if os.getpgrp()!=os.getpid():raise RuntimeError('static coordinator must run in its own process group (use the benchmark runner)')
    started=int(time.monotonic()*1e9);jobs=[];records=[]
    try:
        for domain,g in enumerate(groups):
            folder=Path('domain-%d'%domain);folder.mkdir()
            processes=[(i,p) for i,p in enumerate(plan['phase1']) if p['domain']==domain]
            networks=plan['phase2']
            cpu_list=os.environ.get('LEGOSIM_V2_STATIC_NETWORK_CPUS')
            network_cpu=None
            if cpu_list:
                cpus=[int(v)for v in cpu_list.split(',')]
                network_cpu=cpus[domain%len(cpus)]
                network=dict(networks[0]);network['args']=['--cpu-list',str(network_cpu),network['cmd']]+list(network['args']);network['cmd']='/usr/bin/taskset'
                networks=[network]
            config=dict(phase1=[p for i,p in processes],phase2=networks)
            (folder/'bench.yml').write_text(json.dumps(config,indent=2)+'\n')
            (folder/'members.txt').write_text(''.join('%d %d %d\n'%(j,*p['chiplet']) for j,(i,p) in enumerate(processes)))
            for name in ['noi_bench.txt','noi_trace.txt']:(folder/name).write_text('')
            for p in Path('.').glob('*_input.bin'):(folder/p.name).symlink_to(Path('..')/p.name)
            cmd=[a.controller,'bench.yml','--sync-tree','--sync-tree-static-leaf','members.txt','--progress-period',str(a.progress_period),'--noi-workers','1']
            if a.debug:cmd.append('--debug')
            log=(folder/'run.log').open('w')
            environment=dict(os.environ,LEGOSIM_V2_NOI_ACTIVE_RECT=" ".join(map(str,g["routers"])))
            proc=subprocess.Popen(cmd,cwd=str(folder),env=environment,stdout=log,stderr=subprocess.STDOUT)
            jobs.append((proc,log,folder,processes))
            records.append(dict(domain=domain,pid=proc.pid,command=cmd,routers=g['routers'],network_cpu=network_cpu,start_ns=int(time.monotonic()*1e9)-started))
        remaining=set(range(len(jobs)))
        while remaining:
            for i in list(remaining):
                status=jobs[i][0].poll()
                if status is None:continue
                records[i].update(exit_status=status,end_ns=int(time.monotonic()*1e9)-started)
                remaining.remove(i)
                if status:raise RuntimeError('static leaf %d exited %d'%(i,status))
            if remaining:time.sleep(.05)
        benches=[];totals={};clocks=[]
        for domain,(proc,log,folder,processes) in enumerate(jobs):
            log.close();text=(folder/'run.log').read_text(errors='replace')
            if 'End of Simulation' not in text or any(int(status) for status in re.findall(r'terminate with status = (\d+)',text)):
                raise RuntimeError('failed leaf simulation: '+str(folder))
            target_cycles=re.findall(r'Benchmark elapses ([0-9]+) cycle',text)
            if not target_cycles:raise RuntimeError('missing leaf target cycles')
            records[domain]['target_cycles']=int(target_cycles[-1])
            print(text,flush=True)
            for j,(global_index,p) in enumerate(processes):
                Path('proc_p1_t%d'%global_index).symlink_to(folder/('proc_p1_t%d'%j),target_is_directory=True)
            benches+=(folder/'noi_bench.txt').read_text().splitlines()
            stats=dict(l.split() for l in (folder/'noi_parallel_stats.txt').read_text().splitlines())
            clocks.append(dict(domain=domain,stats=stats,trace_sha256=hashlib.sha256((folder/'noi_trace.txt').read_bytes()).hexdigest()))
            for key in ['network_elapsed_ns','network_active_ns','sync_wait_ns','sync_calls','router_tasks','serial_rounds']:
                totals[key]=totals.get(key,0)+int(stats.get(key,0))
            profile=dict(l.split() for l in (folder/'sync_tree_profile.txt').read_text().splitlines() if len(l.split())==2)
            if int(profile['late_clamped_records']):raise RuntimeError('late timestamp in static leaf')
        Path('noi_bench.txt').write_text('\n'.join(sorted(benches,key=lambda l:int(l.split()[0])))+'\n')
        totals.update(domains=len(groups),independent_clocks=len(groups),parallel_network_processes=len(groups),root_wall_ns=int(time.monotonic()*1e9)-started,requested_workers=1,pool_workers=0,parallel_rounds=0)
        Path('noi_parallel_stats.txt').write_text(''.join('%s %s\n'%(k,v) for k,v in totals.items()))
        Path('sync_tree_profile.txt').write_text('static_domains %d\nlate_clamped_records 0\nprofiling_enabled 0\n'%len(groups))
        result=dict(result='PASS',scope=__doc__,root_wall_seconds=(int(time.monotonic()*1e9)-started)/1e9,leaves=records,network_clocks=clocks)
        Path('static_domains_summary.json').write_text(json.dumps(result,indent=2)+'\n')
        print('Benchmark elapses %d cycle'%max(record['target_cycles'] for record in records),flush=True)
        print('End of Simulation: static resource-disjoint GM tree',flush=True)
    except BaseException as error:
        Path('static_domains_summary.json').write_text(json.dumps(dict(result='FAIL',error=str(error),leaves=records),indent=2)+'\n')
        # The common runner starts this coordinator in its own process group;
        # all leaf backends inherit it so timeout/failure cleans the whole run.
        if jobs:os.killpg(os.getpgrp(),signal.SIGKILL)
        raise

if __name__=='__main__':main()
