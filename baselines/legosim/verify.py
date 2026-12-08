#!/usr/bin/env python3
"""Check that the independent AE baseline has the required source layout."""
from pathlib import Path

BASE=Path(__file__).resolve().parent
APPLICATIONS=['MLP','DLRM','ResNet-50','MoE','BFS','BS','PageRank','PDE','matmul']


def main():
    required=['install.sh','setup_env.sh','interchiplet/CMakeLists.txt',
              'popnet_chiplet/CMakeLists.txt','snipersim/Makefile',
              'gpgpu-sim/Makefile','benchmark/common/build.mk']
    required += ['benchmark/'+name+'/Makefile' for name in APPLICATIONS]
    required += ['benchmark/'+name+'/run.sh' for name in APPLICATIONS]
    missing=[name for name in required if not (BASE/name).is_file()]
    if missing:
        raise SystemExit('Missing baseline source files: '+', '.join(missing))
    for name in ['source','work','gem5','scale-sim-v2']:
        if (BASE/name).exists():
            raise SystemExit('Obsolete version/component still present: '+name)
    print('PASS independent LEGOSim baseline source layout (file presence only)')


if __name__=='__main__':main()
