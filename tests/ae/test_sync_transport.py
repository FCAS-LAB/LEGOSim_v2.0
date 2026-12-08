#!/usr/bin/env python3
"""Exercise one shared stdin/stdout with competing processes and threads."""
import argparse,os,signal,subprocess,tempfile,time,select,resource
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
p=argparse.ArgumentParser();p.add_argument('--include',type=Path,default=ROOT/'interchiplet/includes');p.add_argument('--base-include',type=Path);p.add_argument('--source',type=Path,default=ROOT/'tests/ae/test_sync_transport.cpp');p.add_argument('--output',type=Path);p.add_argument('--timeout',type=int,default=45);a=p.parse_args()
with tempfile.TemporaryDirectory(prefix='sync-rpc-stress-') as temporary:
    binary=Path(temporary)/'stress'
    if a.output is None:a.output=Path(temporary)/'transport.log'
    subprocess.run(['g++','-std=c++11','-O2','-pthread','-I'+str(a.include)]+(['-I'+str(a.base_include)] if a.base_include else [])+[str(a.source),'-o',str(binary)],check=True)
    child=subprocess.Popen([str(binary)],cwd=temporary,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,start_new_session=True,preexec_fn=lambda:resource.setrlimit(resource.RLIMIT_CORE,(0,0)))
    deadline=time.monotonic()+a.timeout;count=0;seen=set();pending=b'';result=b''
    try:
        with a.output.open('wb') as log:
            while time.monotonic()<deadline:
                ready,_,_=select.select([child.stdout],[],[],1)
                if not ready:
                    if child.poll() is not None:break
                    continue
                data=os.read(child.stdout.fileno(),65536)
                if not data:break
                log.write(data);pending+=data;result+=data
                while b'\n' in pending:
                    line,pending=pending.split(b'\n',1)
                    if line.startswith(b'[INTERCMD] CYCLE '):
                        tokens=line.split();assert len(tokens)==3,line
                        cycle=int(tokens[2]);assert cycle not in seen;seen.add(cycle);count+=1
                        child.stdin.write(('[INTERCMD] SYNC %d %d\n'%(cycle,cycle+64)).encode());child.stdin.flush()
            assert child.wait(timeout=2)==0
            assert count==2000 and b'PASS_SYNC_TRANSPORT responses=2000' in result,(count,result[-2000:])
        print('PASS shared transport:2000 tagged replies,2 processes,4 threads,fragmented diagnostics')
    finally:
        try:os.killpg(child.pid,signal.SIGKILL)
        except ProcessLookupError:pass
        child.wait()
