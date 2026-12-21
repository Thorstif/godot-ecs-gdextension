# Notes for Claude

## Building

Binaries go to `demo/addons/sim_ecs/bin/`, which git ignores. Each target writes
its own `manifest-<target>.json` there. Vendor the binaries only when every
manifest shows the same `extension_commit`.

### Windows (MSVC)

```powershell
.\test-windows.ps1                                   # build, native tests, Godot suite, demo, benchmark
.\test-windows.ps1 -Systems examples/project_kernel  # the same, with the example project kernel
```

It writes `sim_ecs.dll`, `manifest-windows.json` and `build.txt`.

### Linux and web from Windows (WSL)

Build both targets in a WSL Ubuntu 24.04 distro:
- Its g++ 13.3 matches the compiler in CI's ubuntu-24.04 runner.
- The script below needs g++, python3 and git in the distro.
- It installs Emscripten 4.0.20, the version CI pins, into `~/emsdk` without
  root. The download happens only on the first run.

Build from a clean clone of the committed tree, so the manifests record a real
commit rather than `unknown` or `-dirty`. Save this as a script file outside the
repo and run it from the repo root: `wsl.exe -d Ubuntu-24.04 -- bash <script>`.
WSL starts in the translated current folder, so `$PWD` is the repo. You can also
pass the repo's WSL path as the first argument.

```bash
#!/usr/bin/env bash
set -euo pipefail
src="$(cd "${1:-$PWD}" && pwd)"
cd ~
if [ ! -d emsdk ]; then git clone -q --depth 1 https://github.com/emscripten-core/emsdk.git; fi
./emsdk/emsdk install 4.0.20 >/dev/null
./emsdk/emsdk activate 4.0.20 >/dev/null
rm -rf ~/sim-ecs-build
git -c safe.directory='*' clone -q "$src" ~/sim-ecs-build
cd ~/sim-ecs-build
bash build.sh linux
source ~/emsdk/emsdk_env.sh >/dev/null 2>&1
bash build.sh web
b=demo/addons/sim_ecs
d="$src/demo/addons/sim_ecs"
cp "$b"/bin/sim_ecs.so "$b"/bin/sim_ecs.wasm "$b"/bin/manifest-linux.json "$b"/bin/manifest-web.json "$d/bin/"
cp "$b/web-build.txt" "$d/"
```

Gotchas:
- **Git Bash path conversion:** when calling WSL from Git Bash, prefix the
  command with `MSYS_NO_PATHCONV=1`. Otherwise Git Bash rewrites `/mnt/c/...`
  paths into its own install folder, and the command fails while still exiting
  with 0.
- **Script files, not inline commands:** don't pass multi-line commands inline
  through `wsl.exe -- bash -c '...'`. Variables like `$b` get expanded or lost
  on the way, so use a script file.
- **build.txt:** don't copy the WSL clone's `build.txt` back over the Windows
  one, which holds the Windows build ID. The Linux ID lives in
  `manifest-linux.json`. `web-build.txt` is web-only and safe to copy.
- **Not tested:** this only builds. The Linux suite (`test.sh`), the web export
  (`web.sh`) and the browser test run in CI on every push.

On Linux itself, run `bash test.sh` for the full suite. For the web build,
activate Emscripten 4.0.20 and run `bash build.sh web`, or run `bash web.sh` for
the export.

## Repository and CI

- The repository uses the SHA-256 object format. Changes go straight to `main`,
  with no feature branches or pull requests, and are committed and pushed only
  when asked.
- To check CI without the `gh` CLI, use curl against the GitHub API:
  `actions/runs?head_sha=<sha>`, then `actions/runs/<id>/jobs`. The jobs are
  verify (Linux and web), windows and pages.
- Parity must stay `93,750 / 9fc5bab7`.
- Git prints LF/CRLF warnings on commit; they are harmless.
