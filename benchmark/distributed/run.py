#!/usr/bin/env python3
"""VI-E2 configuration and local TCP functional check; real hosts use --prepare-only."""
import argparse,datetime,importlib.util,json,os,signal,subprocess,time
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2];BENCH=Path(__file__).resolve().parent

def config(a):
    machines=[dict(id=i,host=a.hosts[i]if a.hosts else '127.0.0.1',cmd_port=a.base_port+i,data_port=a.base_port+1000+2000*i)for i in range(a.machines)]
    if a.workload=='protocol':
        phase=[dict(cmd=str(BENCH/'bin/protocol'),args=list(map(str,[rank,a.repeats,a.bytes]))+(['timing-first']if a.timing_first else[]),log='protocol.%d.log'%rank,is_to_stdout=False,clock_rate=1,chiplet_x=rank//2,chiplet_y=rank%2,machine_id=rank%a.machines)for rank in range(8)]
        net=dict(cmd=str(ROOT/'popnet_chiplet/build/popnet'),args=['-A','4','-c','2','-V','3','-B','12','-O','12','-F','4','-L','1000','-T','100000000','-r','1','-R','0','-I','../noi_bench.txt','-D','../noi_trace.txt','-P'],log='popnet.log',is_to_stdout=False,clock_rate=1,is_noi=True,machine_id=0)
    else:
        spec=importlib.util.spec_from_file_location('bench_runner',str(ROOT/'benchmark/common/run.py'));m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
        plan=m.configuration('MLP',a.profile);phase=plan['phase1'];net=plan['phase2'][0];net['machine_id']=0
        if a.machines>len(phase):raise ValueError('choose AE MLP profile for more machines than smoke simlets')
        for i,p in enumerate(phase):
            p['machine_id']=i%a.machines;p['chiplet_x'],p['chiplet_y']=map(int,p['args'][-2:])
    return dict(machines=machines,coordinator=0,phase1=phase,phase2=[net])

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--config',type=Path);p.add_argument('--machines',type=int,choices=[1,2,4,8],default=2);p.add_argument('--hosts',nargs='+');p.add_argument('--workload',choices=['protocol','mlp'],default='protocol');p.add_argument('--profile',choices=['smoke','ae'],default='smoke');p.add_argument('--base-port',type=int,default=25000);p.add_argument('--repeats',type=int,default=2);p.add_argument('--bytes',type=int,default=131072);p.add_argument('--timeout',type=int,default=180);p.add_argument('--prepare-only',action='store_true');p.add_argument('--timing-first',action='store_true');p.add_argument('--debug',action='store_true');p.add_argument('--output',type=Path);a=p.parse_args()
    if a.hosts and len(a.hosts)!=a.machines:p.error('provide one host per machine')
    if not(1024<=a.base_port<=45000)or min(a.repeats,a.bytes,a.timeout)<1:p.error('invalid limits')
    if a.hosts and not a.prepare_only:p.error('real host deployment uses --prepare-only then launch each machine')
    folder=(a.output or ROOT/'artifact/results/distributed'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')).resolve();folder.mkdir(parents=True,exist_ok=False)
    if a.config:
        source=a.config.resolve();text=source.read_text().replace('$SIMULATOR_ROOT',str(ROOT)).replace('$BENCHMARK_ROOT',str(source.parent))
        try:plan=json.loads(text)
        except ValueError:
            try:import yaml
            except ImportError:raise RuntimeError('Custom non-JSON YAML requires python3-yaml; generated JSON/YAML configs need no extra Python package')
            plan=yaml.safe_load(text)
        a.machines=len(plan['machines'])
        if sorted(m['id']for m in plan['machines'])!=list(range(a.machines)) or plan.get('coordinator',0)!=0:raise ValueError('local launcher requires contiguous IDs and coordinator0')
    else:plan=config(a)
    (folder/'bench.yml').write_text(json.dumps(plan,indent=2)+'\n')
    jobs=[];commands=[];binary=ROOT/'interchiplet/bin/interchiplet_distributed';env=dict(os.environ,SIMULATOR_ROOT=str(ROOT),POPNET_WIRE_TRACE='0')
    for i in range(a.machines):
        local=folder/('machine-%d'%i);local.mkdir()
        if a.workload=='mlp':
            import shutil
            shutil.copy2(ROOT/'benchmark/MLP/temp_data.json',local/'temp_data.json')
        command=[str(binary),'--role','coordinator'if i==0 else'worker','--machine-id',str(i),str(folder/'bench.yml')]
        if a.debug:command.append('--debug')
        commands.append(dict(machine=i,cwd=str(local),command=command))
    (folder/'launch.json').write_text(json.dumps(commands,indent=2)+'\n')
    if a.prepare_only:print(folder);return 0
    started=time.monotonic()
    try:
        for entry in commands:
            log=(Path(entry['cwd'])/'run.log').open('w');job=subprocess.Popen(entry['command'],cwd=entry['cwd'],env=env,stdout=log,stderr=subprocess.STDOUT,start_new_session=True);jobs.append((job,log))
        while any(p.poll()is None for p,l in jobs):
            if any(p.poll()not in [None,0]for p,l in jobs):raise RuntimeError('distributed process failed')
            if time.monotonic()-started>a.timeout:raise TimeoutError('distributed test timed out')
            time.sleep(.05)
        for p,l in jobs:l.close()
        checks=dict(all_machine_success=all(p.returncode==0 for p,l in jobs),all_machine_finished=all('End of Simulation'in(Path(c['cwd'])/'run.log').read_text()for c in commands))
        coord=folder/'machine-0';checks['network_events']=len((coord/'noi_bench.txt').read_text().splitlines())==8*a.repeats*3 if a.workload=='protocol' and not a.config else (coord/'noi_bench.txt').stat().st_size>0
        if a.workload=='protocol' and not a.config:checks['payloads']=sum('PAYLOAD_PASS'in f.read_text()for f in folder.glob('machine-*/proc_p1_t*/protocol.*.log'))==8
        checks['machine_stats']=all((folder/('machine-%d'%i)/('sync_time_machine_%d.csv'%i)).exists()for i in range(a.machines))
        result=dict(result='PASS'if all(checks.values())else'FAIL',checks=checks,wall_seconds=time.monotonic()-started,machines=a.machines,workload=a.workload,scope='Localhost TCP with isolated work directories; functional test, not physical multi-server performance',commands=commands)
    except BaseException as error:
        result=dict(result='FAIL',error=str(error),wall_seconds=time.monotonic()-started)
    finally:
        for process,log in jobs:
            try:os.killpg(process.pid,signal.SIGKILL)
            except ProcessLookupError:pass
            process.wait();log.close()
    (folder/'summary.json').write_text(json.dumps(result,indent=2)+'\n');print(result['result'],folder,flush=True);return int(result['result']!='PASS')
if __name__=='__main__':raise SystemExit(main())
