#!/usr/bin/env python3
"""Check static resource ownership, fail-closed traffic and independent clocks."""
import importlib.util,json,os,subprocess,sys,tempfile
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
spec=importlib.util.spec_from_file_location('static_domains',str(ROOT/'artifact/evaluation/static_domain.py'))
module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module)
with tempfile.TemporaryDirectory(prefix='legosim-v2-static-domains-') as work:
    folder=Path(work);binary=folder/'probe'
    subprocess.run(['g++','-O2','-std=c++11','-pthread','-I'+str(ROOT/'interchiplet/includes'),str(ROOT/'tests/ae/clock_probe.cpp'),'-o',str(binary)],check=True)
    phase=[]
    for d,x in enumerate([0,3]):
        for role in [0,1]:phase.append(dict(cmd=str(binary),args=list(map(str,[x,role,50])),log='probe.%d.%d.log'%(x,role),is_to_stdout=False,clock_rate=1,chiplet=[x,role],domain=d))
    net=dict(cmd=str(ROOT/'popnet_chiplet/build/popnet'),args=['-A','4','-c','2','-V','3','-B','4','-O','4','-F','4','-L','1000','-T','1000000000','-r','1','-R','0','-I','../noi_bench.txt','-D','../noi_trace.txt','-P'],log='popnet.log',is_to_stdout=False,clock_rate=1,is_noi=True)
    plan=dict(phase1=phase,phase2=[net],static_domains=[dict(routers=[0,0,0,1]),dict(routers=[3,0,3,1])])
    module.validate(plan)
    overlap=json.loads(json.dumps(plan));overlap['static_domains'][1]['routers']=[0,0,3,1]
    try:module.validate(overlap);raise AssertionError('accepted overlapping routers')
    except ValueError:pass
    unknown=json.loads(json.dumps(plan));unknown['phase1'][0]['chiplet']=[2,2]
    try:module.validate(unknown);raise AssertionError('accepted undeclared router')
    except ValueError:pass
    (folder/'bench.yml').write_text(json.dumps(plan))
    environment=dict(os.environ,SIMULATOR_ROOT=str(ROOT),POPNET_WIRE_TRACE='0')
    with (folder/'driver.log').open('w') as log:
        status=subprocess.run([sys.executable,str(ROOT/'artifact/evaluation/static_domain.py'),'--plan','bench.yml','--controller',str(ROOT/'interchiplet/bin/interchiplet')],cwd=str(folder),env=environment,stdout=log,stderr=subprocess.STDOUT,start_new_session=True,timeout=30).returncode
    assert status==0,(folder/'driver.log').read_text()[-5000:]
    result=json.loads((folder/'static_domains_summary.json').read_text());assert result['result']=='PASS' and len(result['network_clocks'])==2
    assert len((folder/'noi_bench.txt').read_text().splitlines())==16
    assert all((folder/('proc_p1_t%d'%i)).is_dir() for i in range(4))
    for d in range(2):
        profile=(folder/('domain-%d'%d)/'sync_tree_profile.txt').read_text()
        network=dict(line.split() for line in (folder/('domain-%d'%d)/'noi_parallel_stats.txt').read_text().splitlines())
        assert int(network['active_router_count'])==2 and int(network['physical_router_count'])==16
        assert 'static_leaf 1' in profile and 'tree_rebuilds 0' in profile and 'late_clamped_records 0' in profile
    # Disjoint physical resources must retain the shared-network packet delays.
    shared=folder/'shared';shared.mkdir();(shared/'bench.yml').write_text(json.dumps(dict(phase1=phase,phase2=[net])))
    with (shared/'run.log').open('w') as log:
        status=subprocess.run([str(ROOT/'interchiplet/bin/interchiplet'),'bench.yml','--sync-tree','--sync-tree-fanout','4096','--noi-workers','1'],cwd=str(shared),env=environment,stdout=log,stderr=subprocess.STDOUT,start_new_session=True,timeout=30).returncode
    assert status==0,(shared/'run.log').read_text()[-3000:]
    physical_records=lambda paths:sorted(tuple(map(int,line.split())) for path in paths for line in path.read_text().splitlines())
    assert physical_records([shared/'noi_trace.txt'])==physical_records(list(folder.glob('domain-*/noi_trace.txt'))),'independent subnet changed disjoint resource packet timing'
    # A real out-of-leaf command is rejected by the controller, not routed
    # to a duplicate of another leaf's resources. Run isolated for cleanup.
    bad=folder/'bad';bad.mkdir();(bad/'members.txt').write_text('0 0 0\n1 0 1\n')
    bad_plan=dict(phase1=[dict(p) for p in phase[:2]],phase2=[net]);bad_plan['phase1'][0]['args']=['3','0','0']
    (bad/'bench.yml').write_text(json.dumps(bad_plan))
    import signal,time
    with (bad/'run.log').open('w') as log:
        process=subprocess.Popen([str(ROOT/'interchiplet/bin/interchiplet'),'bench.yml','--sync-tree','--sync-tree-static-leaf','members.txt'],cwd=str(bad),env=environment,stdout=log,stderr=subprocess.STDOUT,start_new_session=True)
        try:assert process.wait(timeout=10)!=0
        finally:
            try:os.killpg(process.pid,signal.SIGKILL)
            except ProcessLookupError:pass
    assert 'cross-domain command' in (bad/'run.log').read_text()
print('PASS static leaves: exclusive routers/VCs, independent popnet processes, no profiling, exact delivery and rejected cross-domain traffic')
