#!/usr/bin/env python3
from pathlib import Path
import subprocess
import sys
root=Path(__file__).resolve().parents[2]
(root/'artifact/results').mkdir(parents=True,exist_ok=True)
subprocess.run(['ctest','--test-dir',str(root/'interchiplet/build'),'--output-on-failure'],check=True)
for test in ['test_dependency_patches.py','test_evaluation.py','test_graph_domains.py','test_static_domains.py','test_popnet.py','test_end_to_end.py','test_bs.py','test_phase_epochs.py']:
    subprocess.run([sys.executable,str(root/'tests/ae'/test)],check=True)
