"""Seed the extension list before the very first Godot 4.7.2 editor scan."""
import pathlib
import sys

project = pathlib.Path(sys.argv[1] if len(sys.argv)>1 else 'demo').resolve()
descriptor = 'addons/sim_ecs/sim_ecs.gdextension'
if not (project/'project.godot').is_file() or not (project/descriptor).is_file():
    raise SystemExit('Pass the directory containing project.godot and addons/sim_ecs')
registry = project/'.godot/extension_list.cfg'
registry.parent.mkdir(exist_ok=True)
entry = 'res://' + descriptor
prior = registry.read_text(encoding='utf8') if registry.exists() else ''
if entry not in prior.splitlines():
    with registry.open('a',encoding='utf8') as f:
        if prior and not prior.endswith('\n'):
            f.write('\n')
        f.write(entry+'\n')
print('Ready:',registry)
