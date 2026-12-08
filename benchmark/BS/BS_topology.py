#!/usr/bin/env python3
"""Generate matching BS worker macro and fixed-Mesh topology without editing sources."""
import argparse
import json
from pathlib import Path


def layout(count):
    if not 1 <= count <= 32:
        raise ValueError('GPU count must be 1..32 (the final summary contains 32 bytes)')
    width=1
    while width*width<count: width+=1
    height=(count+width-1)//width
    return [(i%width,i//width) for i in range(count)], (width,height), max(width,height)+1


def generate(count,engine,bin_dir):
    workers,coordinator,size=layout(count)
    phase=[]
    for x,y in workers:
        phase.append(dict(cmd=bin_dir+'/BS_cu',args=[str(x),str(y)],log='gpu.%d.%d.log'%(x,y),is_to_stdout=False,clock_rate=1,pre_copy='$SIMULATOR_ROOT/gpgpu-sim/configs/tested-cfgs/SM2_GTX480/*'))
    phase.append(dict(cmd='$SIMULATOR_ROOT/snipersim/run-sniper',args=['--',bin_dir+'/BS_c']+list(map(str,coordinator)),log='cpu.%d.%d.log'%coordinator,is_to_stdout=False,clock_rate=1))
    bench,trace=('noi_bench.txt','noi_trace.txt') if engine=='legosim_v2' else ('bench.txt','delayInfo.txt')
    args=['-A',str(size),'-c','2','-V','4','-B','12','-O','12','-F','4','-L','1000','-T','1000000000000','-r','1','-R','0','-I','../'+bench,'-D','../'+trace,'-P']
    noi=dict(cmd='$SIMULATOR_ROOT/popnet_chiplet/build/popnet',args=args,log='popnet.log',is_to_stdout=False,clock_rate=1)
    if engine=='legosim_v2':noi['is_noi']=True
    return dict(phase1=phase,phase2=[noi],bench_file='./bench.txt',delayinfo_file='./delayInfo.txt')


def write(path,text):
    path.parent.mkdir(parents=True,exist_ok=True)
    if not path.exists() or path.read_text()!=text:path.write_text(text)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--gpu-count',type=int,required=True)
    p.add_argument('--header',type=Path,required=True)
    p.add_argument('--yaml',type=Path)
    p.add_argument('--engine',choices=['legosim_v2','legosim'],default='legosim_v2')
    p.add_argument('--bin-dir',default='$BENCHMARK_ROOT/build/smoke/gpus-4/bin')
    a=p.parse_args()
    try:config=generate(a.gpu_count,a.engine,a.bin_dir)
    except ValueError as e:p.error(str(e))
    write(a.header,'#pragma once\n// Generated build configuration.\n#define CHEDDAR_BOOT_ABSTRACT_GPU_COUNT %d\n'%a.gpu_count)
    if a.yaml:write(a.yaml,json.dumps(config,indent=2)+'\n')
