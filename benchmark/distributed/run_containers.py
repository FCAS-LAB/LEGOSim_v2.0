#!/usr/bin/env python3
"""Validate distinct TCP endpoints and isolated FIFO namespaces with Docker."""
import argparse,datetime,json,os,shutil,subprocess,time,uuid
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--machines',type=int,choices=[1,2,4,8],default=2);p.add_argument('--workload',choices=['protocol','mlp'],default='protocol');p.add_argument('--profile',choices=['smoke','ae'],default='smoke');p.add_argument('--bytes',type=int,default=131072);p.add_argument('--repeats',type=int,default=2);p.add_argument('--timing-first',action='store_true');p.add_argument('--image',default=os.environ.get('LEGOSIM_V2_IMAGE','legosim-v2-artifact:u1804'));p.add_argument('--timeout',type=int,default=180);p.add_argument('--output',type=Path);a=p.parse_args()
    relative=(a.output or Path('artifact/results/distributed-containers')/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ'))
    if relative.is_absolute():relative=relative.resolve().relative_to(ROOT)
    dest=ROOT/relative;net='legosim-v2-e2-'+uuid.uuid4().hex[:10];names=[net+'-'+str(i)for i in range(a.machines)];jobs=[]
    user=str(os.getuid())+':'+str(os.getgid());mount=str(ROOT)+':/workspace/sim';common=['docker','run','--rm','--user',user]
    prep=common+['-v',mount,'-w','/workspace/sim',a.image,'benchmark/distributed/run.sh','--prepare-only','--machines',str(a.machines),'--workload',a.workload,'--profile',a.profile,'--hosts']+['node%d'%i for i in range(a.machines)]+['--output',str(relative),'--bytes',str(a.bytes),'--repeats',str(a.repeats)]+(['--timing-first']if a.timing_first else[])
    subprocess.run(prep,check=True);subprocess.run(['docker','network','create',net],check=True,stdout=subprocess.DEVNULL)
    result=dict(result='FAIL',scope='Separate containers, real TCP/IP endpoints, independent writable work directories; not physical multi-server scaling',machines=a.machines,image=a.image,prepare_command=prep)
    start=time.monotonic()
    try:
        for i in range(a.machines):
            folder=dest/('machine-%d'%i);log=(folder/'container.log').open('w')
            command=common+['--name',names[i],'--network',net,'--network-alias','node%d'%i,'-v',mount+':ro','-v',str(folder)+':/run','-w','/workspace/sim',a.image,'bash','-c','set -e; source setup_env.sh >/dev/null; cd /run; exec "$@"','_','/workspace/sim/interchiplet/bin/interchiplet_distributed','--role','coordinator'if i==0 else'worker','--machine-id',str(i),'/workspace/sim/'+str(relative/'bench.yml')]
            proc=subprocess.Popen(command,stdout=log,stderr=subprocess.STDOUT);jobs.append((proc,log,command))
        while any(p.poll()is None for p,l,c in jobs):
            if any(p.poll()not in [None,0]for p,l,c in jobs):raise RuntimeError('machine failed')
            if time.monotonic()-start>a.timeout:raise TimeoutError('machine timeout')
            time.sleep(.05)
        for proc,log,cmd in jobs:log.close()
        logs=[(dest/('machine-%d'%i)/'container.log').read_text()for i in range(a.machines)]
        checks=dict(success=all(p.returncode==0 for p,l,c in jobs),finished=all('End of Simulation'in s for s in logs),network=(dest/'machine-0/noi_bench.txt').stat().st_size>0)
        if a.workload=='protocol':
            checks['payloads']=sum('PAYLOAD_PASS'in f.read_text()for f in dest.glob('machine-*/proc_p1_t*/protocol.*.log'))==8
            checks['exact_packets']=len((dest/'machine-0/noi_bench.txt').read_text().splitlines())==24*a.repeats
        result.update(result='PASS'if all(checks.values())else'FAIL',checks=checks,commands=[c for p,l,c in jobs])
    except BaseException as error:result['error']=str(error)
    finally:
        for name in names:subprocess.run(['docker','rm','-f',name],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        for process,log,cmd in jobs:process.wait();log.close()
        subprocess.run(['docker','network','rm',net],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    result['wall_seconds']=time.monotonic()-start;(dest/'container-summary.json').write_text(json.dumps(result,indent=2)+'\n');print(result['result'],dest);return int(result['result']!='PASS')
if __name__=='__main__':raise SystemExit(main())
