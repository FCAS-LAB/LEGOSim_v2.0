#!/usr/bin/env bash
set -Eeuo pipefail
ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"
python3 - <<'PY'
from pathlib import Path
import hashlib,json,subprocess
root=Path.cwd();index=root/'.changed_files';index.mkdir(exist_ok=True)
for name in ['snipersim','gpgpu-sim','popnet_chiplet']:
    source=root/name
    patch=subprocess.check_output(['git','diff','--binary','--no-ext-diff','HEAD'],cwd=str(source))
    paths=subprocess.check_output(['git','diff','--name-only','HEAD'],cwd=str(source)).decode().splitlines()
    # SDK download caches and nested repositories are not integration source.
    for rel in subprocess.check_output(['git','ls-files','--others','--exclude-standard'],cwd=str(source)).decode().splitlines():
        f=source/rel
        if f.is_file() and f.suffix in ['.cc','.cpp','.h','.hpp','.c','.cmake']:
            result=subprocess.run(['git','diff','--no-index','--binary','--','/dev/null',rel],cwd=str(source),stdout=subprocess.PIPE)
            if result.returncode not in [0,1]:raise RuntimeError('Could not export '+str(f))
            patch+=result.stdout;paths.append(rel)
    target=root/'interchiplet/patch'/(name+'.diff');target.write_bytes(patch)
    files={rel:hashlib.sha256((source/rel).read_bytes()).hexdigest() if (source/rel).is_file() else None for rel in sorted(set(paths))}
    data=dict(base_commit=subprocess.check_output(['git','rev-parse','HEAD'],cwd=str(source)).decode().strip(),patch_sha256=hashlib.sha256(patch).hexdigest(),files=files)
    (index/(name+'.json')).write_text(json.dumps(data,indent=2)+'\n')
    print(name,len(files),'integration files')
PY
