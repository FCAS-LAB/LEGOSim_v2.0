#!/usr/bin/env python3
"""Apply and verify the pinned simulator integration patches."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

BACKENDS = ('snipersim', 'gpgpu-sim', 'popnet_chiplet')
ROOT = Path(__file__).resolve().parents[2]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest() if path.is_file() else None


def apply_backend(root, name):
    metadata = json.loads((root / '.changed_files' / (name + '.json')).read_text())
    patch = root / 'interchiplet/patch' / (name + '.diff')
    source = root / name
    if digest(patch) != metadata['patch_sha256']:
        raise RuntimeError('Patch checksum mismatch: ' + name)
    if not source.is_dir():
        raise RuntimeError('Initialize the submodule before applying patches: ' + name)
    environment = dict(os.environ)
    # Avoid interpreting an expanded source archive as part of a parent checkout.
    for key in ['GIT_DIR', 'GIT_WORK_TREE', 'GIT_INDEX_FILE']:
        environment.pop(key, None)
    environment['GIT_CEILING_DIRECTORIES'] = str(source.parent.resolve())
    if (source / '.git').exists():
        head = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=str(source),
                                       env=environment).decode().strip()
        if head != metadata['base_commit']:
            raise RuntimeError('Unexpected submodule version for %s: expected %s, got %s'
                               % (name, metadata['base_commit'], head))
    def matches():
        return all(digest(source / path) == expected
                   for path, expected in metadata['files'].items())
    if matches():
        print('Integration sources verified: ' + name, flush=True)
        return
    subprocess.run(['git', 'apply', '--check', '--whitespace=nowarn', str(patch)],
                   cwd=str(source), env=environment, check=True,
                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True)
    subprocess.run(['git', 'apply', '--whitespace=nowarn', str(patch)],
                   cwd=str(source), env=environment, check=True,
                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True)
    if not matches():
        raise RuntimeError('Patched source checksum mismatch: ' + name)
    print('Integration patch applied and verified: ' + name, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--backend', action='append', choices=BACKENDS,
                        help='Apply only the selected backend (repeatable)')
    args = parser.parse_args()
    for name in args.backend or BACKENDS:
        apply_backend(ROOT, name)


if __name__ == '__main__':
    try:
        main()
    except (RuntimeError, subprocess.CalledProcessError) as error:
        print(getattr(error, 'stderr', None) or str(error), file=sys.stderr)
        raise SystemExit(1)
