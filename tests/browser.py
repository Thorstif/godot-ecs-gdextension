"""Exercise the exported game with and without isolation on loopback.

Usage: python3 tests/browser.py. Passes only when the page reports both parity
fixtures for the build in web-build.txt, without uncaught page errors. With
SIM_ECS_SYSTEMS set (a build with a project kernel folder), the page must also
report that the example project kernel matched its reference in the browser.
"""
import os
import functools
import http.server
import pathlib
import threading
from playwright.sync_api import sync_playwright

class Handler(http.server.SimpleHTTPRequestHandler):
    def end_headers(self):
        if self.server.isolate:
            self.send_header("Cross-Origin-Opener-Policy", "same-origin")
            self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        super().end_headers()

repo = pathlib.Path(__file__).resolve().parents[1]
root = repo / "build" / "web"
if not (root / "index.html").exists():
    raise SystemExit("Run web.sh first")
build = (repo / "demo" / "addons" / "sim_ecs" / "web-build.txt").read_text().strip()

kernel = bool(os.environ.get("SIM_ECS_SYSTEMS"))
def matches(text, iso):
    return ("PASS" in text and "9fc5bab7" in text and build in text
            and "coi=" + str(iso).lower() in text
            and (not kernel or "project kernel ok" in text))
with sync_playwright() as playwright:
    browser = playwright.chromium.launch(executable_path=os.environ.get("CHROMIUM"),args=["--enable-unsafe-swiftshader"])
    passed = []
    for iso in (False, True):
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0),
              functools.partial(Handler, directory=str(root))) as server:
            server.isolate = iso
            threading.Thread(target=server.serve_forever,daemon=True).start()
            page = browser.new_page()
            errors = []
            page.on("console",lambda msg: print(msg.text))
            page.on("pageerror",lambda error: (print(error), errors.append(str(error))))
            try:
                with page.expect_console_message(
                        predicate=lambda m: matches(m.text, iso),timeout=60000):
                    page.goto(f"http://127.0.0.1:{server.server_port}/index.html")
                if errors:
                    raise RuntimeError(f"{len(errors)} uncaught page error(s)")
                passed.append(iso)
            except Exception as exc:
                print(f"isolation={iso} failed: {exc}")
            finally:
                page.close()
                server.shutdown()
    browser.close()
    print("Passing isolation modes",passed)
    if len(passed)!=2:
        raise SystemExit(1)
