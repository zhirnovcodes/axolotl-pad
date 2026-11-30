// Audio-thread cost benchmark: runs build/web/axolotl-pad.wasm in Node and times ap_process over 128-frame
// blocks at 48 kHz, with the settings of ivan-daw's AllInstruments preset (node n7). Not a CI gate.
//
//   node scripts/bench.mjs                      prints the table (ms per 128-frame block)
//   node scripts/bench.mjs --render out.f32     also writes the "preset, 4 notes" case: 10 s held + 6 s tail,
//                                               interleaved stereo float32, for a before / after comparison
//   node scripts/bench.mjs --compare a.f32 b.f32  peak and RMS difference between two renders, in dB
//   node scripts/bench.mjs --wasm a.wasm --wasm b.wasm   one column per build, timed interleaved (before / after)
//
// Build the wasm first: emcmake cmake -S . -B build/web ... && cmake --build build/web --target axolotl-pad

import { readFileSync, writeFileSync } from 'node:fs'
import { dirname, join } from 'node:path'
import { fileURLToPath } from 'node:url'

const root = join(dirname(fileURLToPath(import.meta.url)), '..')
const args = process.argv.slice(2)
const opt = (name) => {
    const i = args.indexOf(name)
    return i >= 0 ? args[i + 1] : undefined
}

if (args[0] === '--compare') {
    const a = new Float32Array(readFileSync(args[1]).buffer.slice(0))
    const b = new Float32Array(readFileSync(args[2]).buffer.slice(0))
    const n = Math.min(a.length, b.length)
    let peak = 0, peakRef = 0, sq = 0, sqRef = 0
    for (let i = 0; i < n; ++i) {
        const d = Math.abs(a[i] - b[i])
        peak = Math.max(peak, d)
        peakRef = Math.max(peakRef, Math.abs(a[i]))
        sq += d * d
        sqRef += a[i] * a[i]
    }
    const db = (x) => (x > 0 ? (20 * Math.log10(x)).toFixed(1) : '-inf')
    console.log(`frames ${n / 2}${a.length !== b.length ? ` (lengths differ: ${a.length} vs ${b.length})` : ''}`)
    console.log(`signal peak ${db(peakRef)} dBFS, RMS ${db(Math.sqrt(sqRef / n))} dBFS`)
    console.log(`difference peak ${db(peak)} dBFS, RMS ${db(Math.sqrt(sq / n))} dBFS`)
    process.exit(0)
}

const RATE = 48000
const BLOCK = 128
const SECONDS = 10

const params = JSON.parse(readFileSync(join(root, 'params.json'), 'utf8')).params
const index = Object.fromEntries(params.map((p, i) => [p.id, i]))
const samplesJson = JSON.parse(readFileSync(join(root, 'samples/samples.json'), 'utf8')).samples

// ivan-daw apps/daw/public/presets/allinstruments.mobile.json, node n7.
const PRESET = {
    filterDw1: 0.5875, filterPos1: 0.7125, reverbDw1: 0.74375, reverbFeedback1: 0.375, delayDw1: 0.2, delayTime1: 0.6923077,
    filterDw2: 0.68125, filterPos2: 0.275, reverbDw2: 0.51875, reverbFeedback2: 0.2, delayDw2: 0.875, delayTime2: 0.6485577,
    oscMix: 0.5, lfo1Amp: 0.65, lfo1Time: 0.8236842, lfo2Amp: 0.35, lfo2Time: 0.9424342,
    lfo1Type: 2, lfo1Map: 1, lfo1Sync: 1, lfo1Retrig: 0, lfo1Offset: 0,
    lfo2Type: 2, lfo2Map: 7, lfo2Sync: 1, lfo2Retrig: 0, lfo2Offset: 0,
    osc1On: 1, osc1Sample: 0, osc1Vol: 1, osc1Pan: 0, osc2On: 1, osc2Sample: 3, osc2Vol: 1, osc2Pan: 0,
    osc1Attack: 0.3, osc1Release: 0.3, osc2Attack: 0.3, osc2Release: 0.3,
    unisonValue: 0.15, unisonVoices: 0, mixType: 1,
    lfo3Amp: 0.78125, lfo3Time: 1, lfo3Type: 2, lfo3Map: 12, lfo3Sync: 1, lfo3Retrig: 0, lfo3Offset: 0,
    osc1Oct: 0, osc2Oct: 0, osc1Detune: 0, osc2Detune: 0,
}
const FX_ORDER = [[2, 0, 1], [2, 0, 1]]
const NOTES = [48, 55, 60, 64, 67, 71, 74, 79]
const DRY = { filterDw1: 0, filterDw2: 0, reverbDw1: 0, reverbDw2: 0, delayDw1: 0, delayDw2: 0 }

const CASES = [
    { name: 'preset, 1 note', notes: 1 },
    { name: 'preset, 4 notes', notes: 4 },
    { name: 'preset, 8 notes', notes: 8 },
    { name: '4 notes, all effects off', notes: 4, set: DRY },
    { name: '4 notes, filter only', notes: 4, set: { ...DRY, filterDw1: 0.5875, filterDw2: 0.68125 } },
    { name: '4 notes, reverb only', notes: 4, set: { ...DRY, reverbDw1: 0.74375, reverbDw2: 0.51875 } },
    { name: '4 notes, delay only', notes: 4, set: { ...DRY, delayDw1: 0.2, delayDw2: 0.875 } },
    { name: '4 notes, osc 2 off', notes: 4, set: { osc2On: 0 } },
    { name: 'no notes, 60 s after a chord', notes: 0 },
]

function readWav(path) {
    const buf = readFileSync(path)
    let p = 12, fmt, data
    while (p + 8 <= buf.length) {
        const id = buf.toString('ascii', p, p + 4)
        const size = buf.readUInt32LE(p + 4)
        if (id === 'fmt ') fmt = { format: buf.readUInt16LE(p + 8), channels: buf.readUInt16LE(p + 10), rate: buf.readUInt32LE(p + 12), bits: buf.readUInt16LE(p + 22) }
        if (id === 'data') data = buf.subarray(p + 8, p + 8 + size)
        p += 8 + size + (size & 1)
    }
    const bytes = fmt.bits / 8
    const frames = Math.floor(data.length / (bytes * fmt.channels))
    const ch = Array.from({ length: fmt.channels }, () => new Float32Array(frames))
    for (let f = 0; f < frames; ++f) {
        for (let c = 0; c < fmt.channels; ++c) {
            const o = (f * fmt.channels + c) * bytes
            let v
            if (fmt.format === 3) v = data.readFloatLE(o)
            else if (fmt.bits === 16) v = data.readInt16LE(o) / 32768
            else if (fmt.bits === 24) v = data.readIntLE(o, 3) / 8388608
            else v = data.readInt32LE(o) / 2147483648
            ch[c][f] = v
        }
    }
    return { rate: fmt.rate, ch }
}

const wasmPaths = args.flatMap((a, i) => (a === '--wasm' ? [args[i + 1]] : []))
if (wasmPaths.length === 0) wasmPaths.push(join(root, 'build/web/axolotl-pad.wasm'))
const modules = await Promise.all(wasmPaths.map((p) => WebAssembly.compile(readFileSync(p))))
const wavs = samplesJson.map((s) => readWav(join(root, 'samples', s.file)))

async function makeEngine(module = modules[0]) {
    const instance = await WebAssembly.instantiate(module, { env: { emscripten_notify_memory_growth() {} } })
    const core = instance.exports
    core._initialize?.()
    const engine = core.ap_create(RATE, 1)
    const heap = () => new Float32Array(core.memory.buffer)
    samplesJson.forEach((s, i) => {
        const w = wavs[i]
        const ptrs = w.ch.map((c) => {
            const ptr = core.ap_alloc(c.length * 4)
            heap().set(c, ptr / 4)
            return ptr
        })
        core.ap_set_sample(engine, i, ptrs[0], ptrs[1] ?? 0, w.ch[0].length, w.rate, s.rootNote, s.loopStart, s.loopEnd, s.crossfade)
    })
    const left = core.ap_alloc(BLOCK * 4)
    const right = core.ap_alloc(BLOCK * 4)
    let beat = 0
    return {
        core,
        set(values) {
            for (const [id, v] of Object.entries(values)) core.ap_set_param(engine, index[id], v)
        },
        order(o) {
            o.forEach((abc, osc) => core.ap_set_fx_order(engine, osc, ...abc))
        },
        midi: (status, d1, d2) => core.ap_midi(engine, 0, status, d1, d2),
        block(out, at) {
            core.ap_transport(engine, 1, 120, beat, 4, 4, 0)
            core.ap_process(engine, BLOCK, left, right)
            beat += (BLOCK / RATE) * 2
            if (out) {
                const h = heap()
                for (let k = 0; k < BLOCK; ++k) {
                    out[(at + k) * 2] = h[left / 4 + k]
                    out[(at + k) * 2 + 1] = h[right / 4 + k]
                }
            }
        },
        voices: () => core.ap_active_voices(engine),
    }
}

// Sets up a case: preset, the case's changes, its notes held (or a chord played and its tail waited out).
async function prepare(c, module) {
    const e = await makeEngine(module)
    e.set(PRESET)
    e.set(c.set ?? {})
    e.order(FX_ORDER)
    if (c.notes === 0) {
        NOTES.slice(0, 4).forEach((n) => e.midi(0x90, n, 100))
        for (let b = 0; b < (RATE / BLOCK) * 2; ++b) e.block()
        NOTES.slice(0, 4).forEach((n) => e.midi(0x80, n, 0))
        // 60 s: delay 2 at feedback 0.875 takes ~25 s to fall 120 dB.
        for (let b = 0; b < (RATE / BLOCK) * 60; ++b) e.block()
    } else {
        NOTES.slice(0, c.notes).forEach((n) => e.midi(0x90, n, 100))
        for (let b = 0; b < RATE / BLOCK; ++b) e.block() // past the attack
    }
    return e
}

const renderPath = opt('--render')
if (renderPath) {
    // Preset, 4 notes: 10 s held, then 6 s of tail.
    const e = await makeEngine()
    e.set(PRESET)
    e.order(FX_ORDER)
    const notes = NOTES.slice(0, 4)
    notes.forEach((n) => e.midi(0x90, n, 100))
    const held = Math.ceil((SECONDS * RATE) / BLOCK)
    const tail = Math.ceil((6 * RATE) / BLOCK)
    const out = new Float32Array((held + tail) * BLOCK * 2)
    for (let b = 0; b < held + tail; ++b) {
        if (b === held) notes.forEach((n) => e.midi(0x80, n, 0))
        e.block(out, b * BLOCK)
    }
    writeFileSync(renderPath, Buffer.from(out.buffer))
    console.log(`wrote ${renderPath}: ${out.length / 2} frames, voices after the tail: ${e.voices()}`)
}

// Timing on a busy machine is noisy, so every case is timed in many 1 s slices, round-robin across the cases
// and the builds, and the fastest slice counts. Round 0 is a warm-up (V8 tiers wasm up after a while).
const ROUNDS = Number(opt('--rounds') ?? 20)
const SLICE = Math.ceil(RATE / BLOCK)
const runs = []
for (const c of CASES) for (const m of modules) runs.push({ c, e: await prepare(c, m), best: Infinity, voices: 0 })
for (let round = 0; round <= ROUNDS; ++round) {
    for (const r of runs) {
        let v = 0
        const t0 = process.hrtime.bigint()
        for (let b = 0; b < SLICE; ++b) {
            r.e.block()
            v += r.e.voices()
        }
        const ms = Number(process.hrtime.bigint() - t0) / 1e6 / SLICE
        if (round > 0) r.best = Math.min(r.best, ms)
        r.voices = v / SLICE
    }
}
const blockMs = (BLOCK / RATE) * 1000
const names = wasmPaths.map((p) => p.split(/[\/]/).pop())
console.log(`ms per ${BLOCK}-frame block at ${RATE} Hz, fastest 1 s slice of ${ROUNDS} (a block has ${blockMs.toFixed(2)} ms)\n`)
console.log(`| Case | voices | ${names.map((n) => `${n} ms (% of block)`).join(' | ')} |`)
console.log(`| --- | ---: | ${names.map(() => '---:').join(' | ')} |`)
CASES.forEach((c, k) => {
    const row = runs.slice(k * modules.length, (k + 1) * modules.length)
    const cells = row.map((r) => `${r.best.toFixed(4)} (${((r.best / blockMs) * 100).toFixed(1)}%)`)
    console.log(`| ${c.name} | ${row[0].voices.toFixed(1)} | ${cells.join(' | ')} |`)
})
