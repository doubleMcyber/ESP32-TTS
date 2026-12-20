"""Rebuild the offline voice from a read-only firmware checkout. No network access."""
from pathlib import Path
import hashlib
import json
import os
import re
import shutil
import subprocess
import wave
import zlib

ROOT = Path(__file__).resolve().parents[2]
os.chdir(ROOT)
V = Path('vendor/ESP32-TTS')
SDK = ROOT/'review/tmp/r2/emsdk-4.0.23'
TMP = ROOT/'review/tmp/r2/voice'
OUT = ROOT/'public/voice'
TMP.mkdir(parents=True, exist_ok=True)
OUT.mkdir(parents=True, exist_ok=True)
if (SDK/'.emscripten').is_file():
    os.environ['EM_CONFIG'] = str(SDK/'.emscripten')
    os.environ['PATH'] = str(SDK/'upstream/emscripten') + os.pathsep + os.environ['PATH']
os.environ['EMCC_CORES'] = '4'
espeak = V/'components/espeak-ng'
main = V/'main'
def sha(b):
    return hashlib.sha256(b).hexdigest()

def run(*args):
    subprocess.run(args,check=True)

def data(file):
    return json.loads((V/file).read_text())

def capture():
    path = Path('runs/20260826T001718.306602Z')
    fw = data(path/'firmware.json')
    start, end = fw['begin'], fw['end']
    assert start['firmware_commit']=='01dbb64' and start['reset_reason']==1
    assert start['nonce']==end['nonce'] and start['nonce'] in (V/path/'serial.log').read_text()
    contract = data('demo/contract.json')
    assert start['phrase']==contract['phrase'] and start['model_sha256']==contract['sha256']['model_q8']
    with wave.open(str(V/path/'audio.wav'),'rb') as wav:
        assert wav.getframerate()==start['sample_rate']==22050
        assert wav.getsampwidth()==2 and wav.getnchannels()==1
        assert wav.getnframes()==end['samples']==start['expected_samples']
        pcm = wav.readframes(wav.getnframes())
    assert zlib.crc32(pcm)==end['pcm_crc32']
    assert sha(pcm)==data(path/'metrics.json')['sha256']=='e335c8564c19c12809b317013be019835262f886594b1d283d0f4e849fa15a4d'
    shutil.copyfile(V/path/'audio.wav',OUT/'legacy.wav')
    print('Serial capture',path,start['firmware_commit'],end['samples'],'PCM SHA-256',sha(pcm))

def compile_voice():
    print('Firmware',subprocess.check_output(['git','-C',V,'rev-parse','HEAD'],text=True).strip())
    manifest = data('main/model/manifest.json')['artifacts']
    models = dict(aw='hq/acoustic/weights_q8.bin',ap='hq/acoustic/params_f32.bin',
                  vw='hq/vocoder/weights_q8.bin',vp='hq/vocoder/params_f32.bin',lut='hq_tanh_lut_f32.bin')
    names = {'main/model/'+name:'/'+key for key,name in models.items()}
    for item in manifest:
        path = item['path']
        if path.startswith('spiffs/') and not path.startswith(('spiffs/COPYING','spiffs/README')):
            names[path]='/espeak/'+path[7:]
    embedded=[]
    for path,mem in names.items():
        item=next(m for m in manifest if m['path']==path)
        blob=(V/path).read_bytes()
        assert len(blob)==item['bytes'] and sha(blob)==item['sha256'],path
        embedded.extend(['--embed-file',str(V/path)+'@'+mem])
        print(path, len(blob),sha(blob))
    # Compile the firmware's portable matrix kernel in place of Xtensa SIMD.
    # Its host harness main is private and discarded by the linker.
    opts=['-O3','-std=gnu11','-ffp-contract=off','-I'+str(main),
          '-DHQ_ACOUSTIC_FAST_MATH','-DSNT_HQ_FARGAN_HOST_MATVEC',
          '-DSNT_HQ_FARGAN_Q8_TILE','-DSNT_HQ_FARGAN_Q8_RESIDENT',
          '-DSNT_HQ_FARGAN_FLOAT_CACHE_LIMIT=20560']
    kernel=TMP/'kernel.o'
    run('emcc',*opts,'-Dmain=unused_host_test','-c',V/'tools/hq_runtime_experiment_test.c','-o',kernel)
    libsrc=re.findall(r'"((?:libespeak-ng|ucd-tools)/[^"]+\.c)"',(espeak/'CMakeLists.txt').read_text())
    assert len(libsrc)==33
    inc=[espeak,espeak/'libespeak-ng',espeak/'include',espeak/'ucd-tools/include',V/'tools/host_stubs']
    run('emcc',*opts,'-DHAVE_CONFIG_H',*['-I'+str(p) for p in inc],
        'tools/voice/bridge.c',main/'g2p/esp_g2p.c',main/'hq_acoustic.c',main/'hq_fargan.c',kernel,
        *[espeak/src for src in libsrc],*embedded,'-sMODULARIZE','-sEXPORT_ES6','-sENVIRONMENT=worker,node',
        '-sEXPORTED_FUNCTIONS=_start_voice,_speak_line,_input_line,_samples,_phonemes',
        '-sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAP16,HEAP32','-sSTACK_SIZE=1048576',
        '-sINITIAL_MEMORY=16777216','-sMALLOC=emmalloc','--no-entry','-o',TMP/'engine.mjs')
    for name in ('engine.mjs','engine.wasm'):
        buf=(TMP/name).read_bytes()
        assert b'/Users/' not in buf
        print(name,len(buf),sha(buf))
        (OUT/name).write_bytes(buf)
    with (OUT/'notices.txt').open('wb') as target:
        for name in ['COPYING','COPYING.UCD','COPYING.APACHE','COPYING.BSD2']:
            target.write((espeak/name).read_bytes()+b'\n')
        sdk=Path(shutil.which('emcc')).resolve().parent
        for name in ['LICENSE','system/lib/libc/musl/COPYRIGHT']:
            target.write((sdk/name).read_bytes()+b'\n')

if __name__=='__main__':
    capture()
    compile_voice()
