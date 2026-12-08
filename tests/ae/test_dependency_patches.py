#!/usr/bin/env python3
"""Check patch installation, idempotence, pin validation and expanded archives."""
from pathlib import Path
import hashlib
import importlib.util
import json
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('integration_patches', ROOT / 'interchiplet/patch/apply.py')
patches = importlib.util.module_from_spec(spec)
spec.loader.exec_module(patches)


def git(path, *args):
    return subprocess.check_output(['git', *args], cwd=str(path), stderr=subprocess.PIPE)


with tempfile.TemporaryDirectory() as temp:
    root = Path(temp) / 'checkout'
    source = root / 'popnet_chiplet'
    source.mkdir(parents=True)
    git(root, 'init', '--quiet')
    git(source, 'init', '--quiet')
    file = source / 'integration.cc'
    file.write_text('original\n')
    git(source, 'add', 'integration.cc')
    git(source, '-c', 'user.name=Patch test', '-c', 'user.email=test@localhost',
        'commit', '--quiet', '-m', 'Pinned source')
    pin = git(source, 'rev-parse', 'HEAD').decode().strip()
    file.write_text('original\nintegration\n')
    expected = hashlib.sha256(file.read_bytes()).hexdigest()
    patch = git(source, 'diff', '--binary', 'HEAD')
    file.write_text('original\n')
    (root / '.changed_files').mkdir()
    (root / 'interchiplet/patch').mkdir(parents=True)
    (root / 'interchiplet/patch/popnet_chiplet.diff').write_bytes(patch)
    metadata = dict(base_commit=pin, patch_sha256=hashlib.sha256(patch).hexdigest(),
                    files={'integration.cc': expected})
    (root / '.changed_files/popnet_chiplet.json').write_text(json.dumps(metadata))
    patches.apply_backend(root, 'popnet_chiplet')
    patches.apply_backend(root, 'popnet_chiplet')
    assert hashlib.sha256(file.read_bytes()).hexdigest() == expected
    git(source, '-c', 'user.name=Patch test', '-c', 'user.email=test@localhost',
        'commit', '--quiet', '--allow-empty', '-m', 'Unexpected version')
    try:
        patches.apply_backend(root, 'popnet_chiplet')
        raise AssertionError('Wrong pin accepted')
    except RuntimeError as error:
        assert 'Unexpected submodule version' in str(error)
    # An expanded archive may live inside a different Git checkout. Applying
    # its patch must target the dependency, rather than silently skipping it.
    archive = Path(temp) / 'archive'
    shutil.copytree(root, archive, ignore=shutil.ignore_patterns('.git'))
    git(archive, 'init', '--quiet')
    archived_file = archive / 'popnet_chiplet/integration.cc'
    archived_file.write_text('original\n')
    patches.apply_backend(archive, 'popnet_chiplet')
    patches.apply_backend(archive, 'popnet_chiplet')
    assert hashlib.sha256(archived_file.read_bytes()).hexdigest() == expected
    archived_file.write_text('user edit\n')
    try:
        patches.apply_backend(archive, 'popnet_chiplet')
        raise AssertionError('Conflicting edit accepted')
    except (RuntimeError, subprocess.CalledProcessError):
        assert archived_file.read_text() == 'user edit\n'
print('PASS integration patches: exact hashes, idempotence, pinned commits, archive paths and preserved conflicting edits')
