#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
backend=${1:-flecs}
./build.sh linux "$backend"
./build.sh web "$backend"
mkdir -p build/web
"${GODOT:-godot}" --headless --path demo --import
"${GODOT:-godot}" --headless --path demo --export-release Web "$PWD/build/web/index.html"
python3 - <<'PY'
from pathlib import Path
root=Path('build/web')
assert (root/'index.wasm').stat().st_size>0
assert any('sim_ecs' in p.name for p in root.rglob('*.wasm')), 'Missing Sim ECS side module'
html=root/'index.html'
build=Path('demo/addons/sim_ecs/web-build.txt').read_text().strip()
data=html.read_text()
assert '</head>' in data
data=data.replace('</head>',f'<script>console.info("Sim ECS {build} / coi=" + String(globalThis.crossOriginIsolated))</script></head>',1)
html.write_text(data)
PY
