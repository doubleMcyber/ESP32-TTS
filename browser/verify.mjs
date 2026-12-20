import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { crc32 } from 'node:zlib'
import { createHash } from 'node:crypto'
import factory from '../../public/voice/engine.mjs'

const fixture=name=>readFileSync('vendor/ESP32-TTS/tools/fixtures/'+name)
const golden=fixture('hq_fargan/audio.f32')
assert.equal(createHash('sha256').update(golden).digest('hex'),'daada6e64bf84f3f64ef8172287da6ad14940e99b75cc1c094695d61191a3214')
const m=await factory({print(){}})
assert.equal(m._start_voice(),0)
const synth=line=>{
  m.HEAPU8.set(new TextEncoder().encode(line+'\0'),m._input_line())
  const n=m._speak_line()
  if(n<=0)return n
  assert.ok(n<=294*160 && n%160===0)
  const pcm=m.HEAP16.slice(m._samples()/2,m._samples()/2+n)
  assert.ok(pcm.some(v=>Math.abs(v)>100))
  return pcm
}
function compare(pcm){
  let err=0,max=0,xy=0,a=0,b=0
  assert.equal(pcm.length*4,golden.length)
  for(const [i,v] of pcm.entries()){
    const f=golden.readFloatLE(i*4),g=v/32767
    xy+=f*g
    a+=f*f
    b+=g*g
    max=Math.max(max,Math.abs(f-g))
    err+=(f-g)**2
  }
  return {max,rmse:Math.sqrt(err/pcm.length),correlation:xy/Math.sqrt(a*b)}
}
const hello=synth('Hello.')
const ids=Array.from(m.HEAP32.slice(m._phonemes()/4,m._phonemes()/4+8))
assert.deepEqual(ids,[0,50,83,54,156,31,4,0])
assert.equal(hello.length,22720)
const comparisons=[]
for(const [line,board] of [['Hello.',2521995372],['Marlon.',362014044],['Rural.',277260592],['Why?',2402074659],['Welcome to the lab.'],['This is a test.']]){
  const result=synth(line)
  assert.ok(result instanceof Int16Array)
  const wasm=crc32(Buffer.from(result.buffer))
  comparisons.push({line,samples:result.length,wasm,board,exact:board?wasm===board:undefined})
}
assert.equal(new Set(comparisons.map(c=>c.wasm)).size,comparisons.length)
assert.ok(synth('')<0&&synth(' '.repeat(96))<0&&synth('abc '.repeat(24))<0)
assert.deepEqual(synth('Hello.'),hello)
const metrics=compare(hello)
console.log(JSON.stringify({ids,comparisons,againstFloatFixture:metrics},null,2))
