#!/usr/bin/env python3
"""Serve isolated UI variants and one explicitly recorded device fixture."""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import re
from urllib.parse import urlsplit

ROOT = Path(__file__).resolve().parents[1]


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--loom-root', type=Path)
    cli.add_argument('--sculpture-root', type=Path)
    cli.add_argument('--host', default='127.0.0.1')
    cli.add_argument('--port', type=int, default=8766)
    args = cli.parse_args()
    variants = {}
    for name, root in [('loom', args.loom_root), ('sculpture', args.sculpture_root)]:
        if root:
            path = root.resolve() / 'prototypes/index.html'
            if not path.is_file():
                cli.error(f'Prototype is missing: {path}')
            variants[name] = path
    if not variants:
        page = ROOT / 'prototypes/index.html'
        if page.is_file():
            match = re.search(r'data-variant=[\"\'](loom|sculpture)[\"\']', page.read_text())
            if match:
                variants[match[1]] = page
    if not variants:
        cli.error('Pass --loom-root and/or --sculpture-root, or run from a variant checkout.')
    assets = {f'/assets/{name}': (ROOT / 'prototypes' / name, kind) for name, kind in [
        ('common.css', 'text/css; charset=utf-8'),
        ('player.js', 'text/javascript; charset=utf-8'),
        ('app.js', 'text/javascript; charset=utf-8')]}
    assets['/fixture.json'] = (ROOT / 'prototypes/fixtures/hello.json', 'application/json')
    assets['/fixture.wav'] = (ROOT / 'prototypes/fixtures/hello.wav', 'audio/wav')
    for path, _ in assets.values():
        if not path.is_file():
            cli.error(f'Shared asset is missing: {path}')
    labels = {'loom': ('Voice loom', 'Text opens into threads, then becomes a waveform.'),
              'sculpture': ('Sound sculpture', 'Rotate and explore a landscape made from the audio.')}
    links = ''.join(f'<a href="/{name}/"><strong>{labels[name][0]}</strong>'
                    f'<span>{labels[name][1]}</span><b>Open prototype ↗</b></a>' for name in variants)
    home = ('''<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Two ways to see a voice</title><style>
:root{color-scheme:light dark;--bg:#f4f5f1;--fg:#17271f;--muted:#56635a;--line:#b7c4b9;--accent:#17623b}
@media(prefers-color-scheme:dark){:root{--bg:#101714;--fg:#edf4ed;--muted:#b5c4b9;--line:#3c5145;--accent:#9bdfae}}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--fg);font:16px/1.55 system-ui,sans-serif}
main{max-width:950px;margin:auto;padding:64px 24px}p{max-width:620px;color:var(--muted)}
h1{font-size:clamp(34px,6vw,62px);line-height:1.08;letter-spacing:-.035em;font-weight:550;margin:30px 0 22px}
nav{display:grid;grid-template-columns:repeat(2,1fr);gap:28px;margin-top:45px}
a{display:flex;flex-direction:column;gap:18px;color:inherit;text-decoration:none;border-top:1px solid var(--line);padding:26px 0}
a:hover strong{color:var(--accent)}a:focus-visible{outline:3px solid var(--accent);outline-offset:8px}
strong{font-size:27px;font-weight:550}span{color:var(--muted)}b{color:var(--accent);font-size:15px;font-weight:550;margin-top:12px}
footer{border-top:1px solid var(--line);padding-top:25px;margin-top:40px;color:var(--muted);font-size:14px}
@media(max-width:600px){main{padding:30px 22px}nav{grid-template-columns:1fr;gap:6px;margin-top:25px}}
</style><main><p>ESP32 speech · prototype comparison</p><h1>Two ways to see a voice.</h1>
<p>Try both with the same captured “Hello.” run and the same playback controls. Choose the experience you want to take onto the board.</p><nav>'''
            + links + '''</nav><footer>Recorded ESP32 audio, 12.35 seconds of computation, 1.42 seconds of speech.
Internal motion is an illustrative reconstruction. These previews do not run the model.</footer></main></html>''').encode()

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            path = urlsplit(self.path).path
            if path == '/':
                data, kind = home, 'text/html; charset=utf-8'
            elif path.rstrip('/') in {f'/{name}' for name in variants}:
                data, kind = variants[path.strip('/')].read_bytes(), 'text/html; charset=utf-8'
            elif path in assets:
                file, kind = assets[path]
                data = file.read_bytes()
            else:
                self.send_error(404, 'Unknown prototype resource')
                return
            self.send_response(200)
            self.send_header('Content-Type', kind)
            self.send_header('Content-Length', str(len(data)))
            self.send_header('Cache-Control', 'no-store')
            self.send_header('X-Content-Type-Options', 'nosniff')
            self.send_header('Content-Security-Policy', "default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; media-src 'self' blob:; connect-src 'self'; object-src 'none'; base-uri 'none'")
            self.end_headers()
            try:
                self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer((args.host, args.port), Handler)
    print(f'Prototype comparison listening on http://{args.host}:{server.server_port}/', flush=True)
    for name, path in variants.items():
        print(f'/{name}/ -> {path}', flush=True)
    print(f'Shared assets and recorded fixture: {ROOT / "prototypes"}', flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == '__main__':
    main()
