#!/usr/bin/env python3
"""Exercise the firmware's actual binary writer with a bounded mock transport."""
import ast
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / 'main/main.c').read_text()
# Reuse the existing C-function extractor without running that script's CLI.
module = ast.parse((ROOT / 'tools/request_contract_test.py').read_text())
extractor = next(n for n in module.body if isinstance(n, ast.FunctionDef) and n.name == 'extract_function')
namespace = {}
exec(compile(ast.Module(body=[extractor], type_ignores=[]), '<extractor>', 'exec'), namespace)
extract = namespace['extract_function']
functions = '\n'.join(extract(source, marker) for marker in (
    'static uint32_t crc32_update(', 'static TickType_t serial_tx_ticks_left(',
    'static int write_all(', 'static int write_frame('))
wire = source[source.index('typedef struct __attribute__((packed))'):source.index('} wire_header_t;') + len('} wire_header_t;')]
constants = '\n'.join(re.findall(r'^#define (?:FRAME_VERSION|SERIAL_TX_CHUNK_BYTES|SERIAL_FRAME_TIMEOUT_MS) .*$', source, re.M))
harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint32_t TickType_t;
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define ESP_OK 0
static int64_t now;
static int mode, locks, drained, flush_error, calls;
static unsigned char sent[7000];
static size_t used, largest;
static int64_t esp_timer_get_time(void) { return now; }
static int usb_serial_jtag_write_bytes(const void *p, size_t n, uint32_t ticks) {
    assert(ticks > 0 && ticks <= 2000); ++calls;
    if (n > largest) largest = n;
    if (mode == 2) return 0;
    if (mode == 3) return -1;
    if (mode == 4) return (int)n + 1;
    if (mode == 1 && n > 1) n /= 2;
    if (mode == 5) now += 800000;
    assert(used + n <= sizeof(sent)); memcpy(sent + used, p, n); used += n;
    return (int)n;
}
static int usb_serial_jtag_wait_tx_done(uint32_t ticks) {
    assert(ticks > 0 && ticks <= 2000); ++drained; return mode == 6 ? -1 : ESP_OK;
}
static int mock_flush(FILE *f) { (void)f; return flush_error; }
static void mock_lock(FILE *f) { (void)f; assert(locks++ == 0); }
static void mock_unlock(FILE *f) { (void)f; assert(--locks == 0); }
#define fflush mock_flush
#define flockfile mock_lock
#define funlockfile mock_unlock
'''
checks = r'''
static void reset(int variant) { mode=variant; now=0; used=largest=0; calls=drained=flush_error=locks=0; }
int main(void) {
    unsigned char payload[6000];
    for (size_t i=0;i<sizeof(payload);++i) payload[i]=(unsigned char)(i*37U);
    for (int variant=0;variant<=1;++variant) {
        reset(variant); assert(write_frame(2,7,payload,sizeof(payload)) == 0);
        assert(used == sizeof(wire_header_t)+sizeof(payload));
        assert(memcmp(sent+sizeof(wire_header_t),payload,sizeof(payload)) == 0);
        assert(largest <= 512 && drained == 1 && locks == 0);
        wire_header_t header; memcpy(&header,sent,sizeof(header));
        assert(header.seq == 7 && header.payload_len == sizeof(payload));
        assert(memcmp(header.magic,"SNT1FRM\0",8) == 0);
    }
    for (int variant=2;variant<=6;++variant) {
        reset(variant); assert(write_frame(2,7,payload,sizeof(payload)) == -1);
        assert(locks == 0);
        if (variant <= 4) assert(calls == 1 && drained == 0);
        if (variant == 5) assert(calls == 3 && drained == 0);
        if (variant == 6) assert(drained == 1);
    }
    reset(0); flush_error=1; assert(write_frame(2,7,payload,3) == -1);
    assert(calls == 0 && locks == 0);
    reset(0); assert(serial_tx_ticks_left(1) == 1); assert(serial_tx_ticks_left(0) == 0);
    assert(write_frame(2,8,payload,3) == 0 && locks == 0);
    puts("serial_tx: exact chunks, partial writes, failures, deadline, drain, lock recovery PASS");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='esp32-serial-tx-') as directory:
    path = Path(directory); cfile = path / 'writer.c'; binary = path / 'writer'
    cfile.write_text(harness + constants + '\n' + wire + '\n' + functions + checks)
    subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer', str(cfile), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
