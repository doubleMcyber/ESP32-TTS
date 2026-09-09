#!/usr/bin/env python3
"""Serve Sound Sculpture with live USB generation and optional prototype views."""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import ipaddress
import json
from pathlib import Path
import re
from urllib.parse import urlsplit

from live_sculpture_bridge import LiveBridgeError, LiveSculptureBridge

ROOT = Path(__file__).resolve().parents[1]
NDJSON_TYPE = 'application/x-ndjson'
NDJSON_WRITE_TIMEOUT = 0.25
MAX_NDJSON_EVENT_BYTES = 256 * 1024


def local_request(headers):
    host = headers.get('Host')
    try:
        parsed_host = urlsplit('//' + host)
        hostname = parsed_host.hostname
        parsed_host.port
        if parsed_host.path or parsed_host.query or parsed_host.fragment:
            return False
        allowed = hostname == 'localhost'
        if not allowed:
            address = ipaddress.ip_address(hostname)
            allowed = address.is_loopback or address.is_private
        if not allowed or parsed_host.username or parsed_host.password:
            return False
        origin = headers.get('Origin')
        if origin:
            parsed_origin = urlsplit(origin)
            if (parsed_origin.scheme not in {'http', 'https'} or
                    parsed_origin.netloc.lower() != host.lower() or
                    parsed_origin.path not in {'', '/'} or
                    parsed_origin.query or parsed_origin.fragment):
                return False
        return True
    except (AttributeError, TypeError, ValueError):
        return False


def accepts_ndjson(headers):
    return any(part.split(';', 1)[0].strip().lower() == NDJSON_TYPE
               for part in headers.get('Accept', '').split(','))


class NdjsonStream:
    def __init__(self, handler):
        self.handler = handler
        self.connected = True
        handler.close_connection = True
        try:
            handler.connection.settimeout(NDJSON_WRITE_TIMEOUT)
            handler.send_response(200)
            handler.send_header('Content-Type', NDJSON_TYPE)
            handler.send_header('Cache-Control', 'no-store')
            handler.send_header('X-Content-Type-Options', 'nosniff')
            handler.send_header('Connection', 'close')
            handler.end_headers()
        except OSError:
            self.connected = False

    def write(self, value):
        if not self.connected:
            return
        data = json.dumps(value, separators=(',', ':')).encode() + b'\n'
        if len(data) > MAX_NDJSON_EVENT_BYTES:
            self.connected = False
            return
        try:
            self.handler.wfile.write(data)
            self.handler.wfile.flush()
        except OSError:
            self.connected = False


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--loom-root', type=Path)
    cli.add_argument('--sculpture-root', type=Path)
    cli.add_argument('--host', default='127.0.0.1')
    cli.add_argument('--port', type=int, default=8766)
    cli.add_argument('--serial-port')
    cli.add_argument('--live-output', type=Path,
                     default=ROOT / 'runs' / 'sound-sculpture-live')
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
    if 'sculpture' in variants:
        assets['/sculpture/assets/live.js'] = (
            variants['sculpture'].parent / 'live.js', 'text/javascript; charset=utf-8')
    for path, _ in assets.values():
        if not path.is_file():
            cli.error(f'Shared asset is missing: {path}')
    live_enabled = bool(args.serial_port and 'sculpture' in variants)
    labels = {'loom': ('Voice loom', 'Explore a recorded ESP32 voice as threads and waveform.'),
              'sculpture': ('Sound sculpture', 'Generate real speech on the connected ESP32.'
                            if live_enabled else 'Rotate and explore a landscape made from the audio.')}
    intro = ('Compare the recorded Voice Loom with live ESP32 generation in Sound Sculpture.'
             if live_enabled else 'Try both with the same captured “Hello.” run and the same playback controls.')
    footer = ('Voice Loom uses recorded ESP32 audio. Sound Sculpture sends your text to the connected board.'
              if live_enabled else 'Recorded ESP32 audio, 12.35 seconds of computation, 1.42 seconds of speech. '
              'Internal motion is an illustrative reconstruction. These previews do not run the model.')
    if len(variants) == 1:
        intro = 'Open the speech view available on this server.'
        footer = ('Sound Sculpture sends your text to the USB-connected ESP32.'
                  if live_enabled else 'Live generation is not connected. Voice Loom, when available, replays recorded audio.')
    links = ''.join(f'<a href="/{name}/"><strong>{labels[name][0]}</strong>'
                    f'<span>{labels[name][1]}</span><b>Open prototype ↗</b></a>' for name in variants)
    home = ('''<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32 speech views</title><style>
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
</style><main><p>ESP32 speech</p><h1>Speech views.</h1>
<p>''' + intro + '''</p><nav>''' + links + '''</nav><footer>''' + footer + '''</footer></main></html>''').encode()

    bridge = LiveSculptureBridge(args.serial_port, args.live_output.resolve())

    class Handler(BaseHTTPRequestHandler):
        def json_response(self, status, value):
            data = json.dumps(value, separators=(',', ':')).encode()
            self.send_response(status)
            self.send_header('Content-Type', 'application/json; charset=utf-8')
            self.send_header('Content-Length', str(len(data)))
            self.send_header('Cache-Control', 'no-store')
            self.send_header('X-Content-Type-Options', 'nosniff')
            self.end_headers()
            try:
                self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                pass

        def do_GET(self):
            path = urlsplit(self.path).path
            if path == '/api/live/status':
                self.json_response(200, bridge.status())
                return
            elif path == '/' and 'sculpture' in variants:
                data, kind = variants['sculpture'].read_bytes(), 'text/html; charset=utf-8'
            elif path in {'/', '/prototypes', '/prototypes/'}:
                data, kind = home, 'text/html; charset=utf-8'
            elif path.rstrip('/') in {f'/{name}' for name in variants}:
                data, kind = variants[path.strip('/')].read_bytes(), 'text/html; charset=utf-8'
            elif path in assets:
                file, kind = assets[path]
                data = file.read_bytes()
            else:
                self.send_error(404, 'Unknown UI resource')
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

        def do_POST(self):
            if urlsplit(self.path).path != '/api/live/generate':
                self.send_error(404, 'Unknown prototype resource')
                return
            if self.headers.get('X-Sculpture-Request') != '1' or not local_request(self.headers):
                self.json_response(403, {'error': 'Request must come from this local preview.'})
                return
            if self.headers.get_content_type() != 'application/json' or self.headers.get('Transfer-Encoding'):
                self.json_response(400, {'error': 'Send an application/json body.'})
                return
            lengths = self.headers.get_all('Content-Length', [])
            try:
                length = int(lengths[0]) if len(lengths) == 1 else -1
            except ValueError:
                length = -1
            if length > 1024:
                self.json_response(413, {'error': 'Request body exceeds 1024 bytes.'})
                return
            if length < 1:
                self.json_response(400, {'error': 'A bounded JSON body is required.'})
                return
            try:
                value = json.loads(self.rfile.read(length))
                text = value['text'] if set(value) == {'text'} else None
            except (UnicodeDecodeError, json.JSONDecodeError, TypeError, KeyError):
                text = None
            if (not isinstance(text, str) or not 1 <= len(text) <= 96 or
                    any(not 32 <= ord(character) <= 126 for character in text)):
                self.json_response(400, {'error': 'Text must be 1-96 printable ASCII characters.'})
                return
            if accepts_ndjson(self.headers):
                stream = NdjsonStream(self)
                try:
                    result = bridge.generate(text, observer=stream.write)
                    stream.write({'type': 'complete', **result})
                except LiveBridgeError as exc:
                    stream.write({'type': 'error', 'error': exc.message, 'status': exc.status})
            else:
                try:
                    self.json_response(200, bridge.generate(text))
                except LiveBridgeError as exc:
                    self.json_response(exc.status, {'error': exc.message})

    server = ThreadingHTTPServer((args.host, args.port), Handler)
    print(f'ESP32 speech UI listening on http://{args.host}:{server.server_port}/', flush=True)
    for name, path in variants.items():
        print(f'/{name}/ -> {path}', flush=True)
    print(f'Shared assets and recorded fixture: {ROOT / "prototypes"}', flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
        bridge.close()


if __name__ == '__main__':
    main()
