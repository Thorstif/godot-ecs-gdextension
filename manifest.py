"""Write the build manifest for one target next to its binary.

Usage: python3 manifest.py TARGET BINARY KERNEL_NAMES COMPILER [PROJECT_KERNELS_DIR]

TARGET is windows, linux, macos or web; BINARY the library just built;
KERNEL_NAMES a file listing the registered kernels (tests/list_kernels.cpp);
COMPILER a one-line description of the compiler. Writes
demo/addons/sim_ecs/bin/manifest-TARGET.json, so each target keeps its own.
The game kernel revision is a digest of the kernel sources outside src/
(systems/ and the project folder), plus the project folder's git commit when
it has one. Rebuild every target from the same inputs before vendoring.
"""
import hashlib
import json
import pathlib
import subprocess
import sys

root = pathlib.Path(__file__).resolve().parent


def git(*args, cwd=root):
    try:
        return subprocess.run(['git', *args], cwd=cwd, capture_output=True, text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return ''


def sources(folder):
    if not folder.is_dir():
        return []
    return sorted(p for p in folder.iterdir() if p.suffix in ('.cpp', '.hpp', '.h') and p.is_file())


def main():
    if len(sys.argv) not in (5, 6):
        raise SystemExit(__doc__)
    target, binary, names, compiler = sys.argv[1:5]
    project = pathlib.Path(sys.argv[5]).resolve() if len(sys.argv) == 6 and sys.argv[5] else None
    if target not in ('windows', 'linux', 'macos', 'web'):
        raise SystemExit('Unknown target ' + target)
    binary = pathlib.Path(binary)
    kernels = [line.strip() for line in pathlib.Path(names).read_text().splitlines() if line.strip()]
    if len(set(kernels)) != len(kernels):
        raise SystemExit('Duplicate kernel names in ' + names)
    digest = hashlib.sha256()
    folders = [root / 'systems'] + ([project] if project else [])
    for folder in folders:
        for path in sources(folder):
            digest.update(path.name.encode() + b'\0')
            digest.update(path.read_bytes().replace(b'\r\n', b'\n') + b'\0')
    project_commit = ''
    if project:
        project_commit = git('rev-parse', 'HEAD', cwd=project)
        if project_commit and git('status', '--porcelain', '--', '.', cwd=project):
            project_commit += '-dirty'
    commit = git('rev-parse', 'HEAD')
    if commit and git('status', '--porcelain', '--', 'src', 'systems'):
        commit += '-dirty'
    manifest = {
        'extension_commit': commit or 'unknown',
        'game_kernels': {
            'folder': project.name if project else '',
            'commit': project_commit,
            'sources_sha256': digest.hexdigest(),
        },
        'compiler': compiler.strip(),
        'precision': 'single',
        'target': target,
        'binary': binary.name,
        'binary_sha256': hashlib.sha256(binary.read_bytes()).hexdigest(),
        'kernels': kernels,
    }
    out = root / 'demo' / 'addons' / 'sim_ecs' / 'bin' / ('manifest-%s.json' % target)
    out.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    print('Manifest:', out.relative_to(root), len(kernels), 'kernels')


main()
