"""Exercise the exported game with and without isolation on loopback."""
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

root = pathlib.Path(__file__).resolve().parents[1] / "build" / "web"
if not (root / "index.html").exists():
    raise SystemExit("Run web.sh first")
with sync_playwright() as playwright:
    browser = playwright.chromium.launch(executable_path=os.environ.get("CHROMIUM"),args=["--enable-unsafe-swiftshader"])
    passed = []
    for iso in (False, True):
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0),
              functools.partial(Handler, directory=str(root))) as server:
            server.isolate = iso
            threading.Thread(target=server.serve_forever,daemon=True).start()
            page = browser.new_page()
            page.on("console",lambda msg: print(msg.text))
            page.on("pageerror",lambda error: print(error))
            try:
                with page.expect_console_message(
                        predicate=lambda m: "9fc5bab7" in m.text and "PASS" in m.text
                          and "coi="+str(iso).lower() in m.text,timeout=60000):
                    page.goto(f"http://127.0.0.1:{server.server_port}/index.html")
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
