#!/usr/bin/env python3
import runpy
import sys
from pathlib import Path
sys.argv[1:1]=['--engine','legosim']
runpy.run_path(str(Path(__file__).resolve().parents[4]/'benchmark/common/run.py'),run_name='__main__')
