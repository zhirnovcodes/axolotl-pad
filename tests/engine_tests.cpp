#include "Engine.h"
#include "Rng.h"
#include "TestKit.h"

#include <algorithm>
#include <memory>
#include <vector>

using namespace ap;

namespace {

constexpr double kRate = 48000.0;

// A 4 s tone at C4 (MIDI 60), looped 0.11 .. 3.5 s like the flute.
struct TestSample {
    std::vector<float> left, right;
    SampleData data;
    TestSample() {
        const int frames = static_cast<int>(kRate * 4.0);
        left.resize(frames);
        right.resize(frames);
        for (int i = 0; i < frames; ++i) {
            const double t = i / kRate;
            const float x = 0.5f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 261.6256 * t));
            left[i] = x;
            right[i] = x;
        }
        data.left = left.data();
        data.right = right.data();
        data.frames = frames;
        data.rate = kRate;
        data.rootNote = 60;
        data.loopStart = 0.11;
        data.loopEnd = 3.5;
    }
};

const TestSample& sample() {
    static TestSample s;
    return s;
}

std::unique_ptr<Engine> makeEngine() {
    auto e = std::make_unique<Engine>(kRate, 1234u);
    e->setSample(0, sample().data);
    return e;
}

// Effects off, osc 2 off, fast envelope: what the voice plays, plainly.
void dry(Engine& e) {
    for (int i : {param::filterDw1, param::reverbDw1, param::delayDw1, param::filterDw2, param::reverbDw2, param::delayDw2}) {
        e.setParam(i, 0.0);
    }
    e.setParam(param::osc2On, 0.0);
    e.setParam(param::oscMix, 0.0);
    e.setParam(param::osc1Attack, 0.0);
    e.setParam(param::osc1Release, 0.0);
}

struct Render {
    std::vector<float> l, r;
};

// Renders `frames`, calling `at(frame)` before each block. Events go to the engine at their exact frame.
template <typename Script>
Render render(Engine& e, int frames, int block, Script script) {
    Render out;
    out.l.assign(frames, 0.0f);
    out.r.assign(frames, 0.0f);
    OutBuffer ob;
    for (int start = 0; start < frames; start += block) {
        const int n = std::min(block, frames - start);
        script(e, start, n);
        e.process(n, out.l.data() + start, out.r.data() + start, ob);
    }
    return out;
}

double rms(const std::vector<float>& x, int from, int to) {
    double sum = 0.0;
    for (int i = from; i < to; ++i) {
        sum += static_cast<double>(x[i]) * x[i];
    }
    return to > from ? std::sqrt(sum / (to - from)) : 0.0;
}

// Calls `fn(e, frameInBlock)` when absolute frame `at` falls in [start, start + n).
template <typename Fn>
void at(int frame, int start, int n, Fn fn) {
    if (frame >= start && frame < start + n) {
        fn(frame - start);
    }
}

void noteOnOff() {
    auto e = makeEngine();
    dry(*e);
    const int off = static_cast<int>(kRate * 0.5);
    const Render out = render(*e, static_cast<int>(kRate), 128, [&](Engine& en, int s, int n) {
        at(0, s, n, [&](int f) { en.midi(f, 0x90, 60, 100); });
        at(off, s, n, [&](int f) { en.midi(f, 0x80, 60, 0); });
    });
    const double attackRms = rms(out.l, 0, static_cast<int>(kRate * 0.010));
    NOTE("note on: rms over the first 10 ms %.4f\n", attackRms);
    CHECK(attackRms > 0.01);
    // Release 0.01 s; 10 ms after it the output is silent.
    const int quiet = off + static_cast<int>(kRate * 0.020);
    CHECK(rms(out.l, quiet, quiet + 4800) < 0.001);
    CHECK(e->activeVoices() == 0);
}

// Counts upward zero crossings to measure the played pitch.
double pitchHz(const std::vector<float>& x, int from, int to) {
    int crossings = 0;
    for (int i = from + 1; i < to; ++i) {
        if (x[i - 1] < 0.0f && x[i] >= 0.0f) {
            ++crossings;
        }
    }
    return crossings / ((to - from) / kRate);
}

// Pitch from the first and last upward zero crossing, interpolated: precise enough for a few cents.
double preciseHz(const std::vector<float>& x, int from, int to) {
    double first = -1.0, last = -1.0;
    int crossings = 0;
    for (int i = from + 1; i < to; ++i) {
        if (x[i - 1] < 0.0f && x[i] >= 0.0f) {
            const double t = (i - 1) + x[i - 1] / static_cast<double>(x[i - 1] - x[i]);
            first = first < 0.0 ? t : first;
            last = t;
            ++crossings;
        }
    }
    return crossings > 1 ? (crossings - 1) * kRate / (last - first) : 0.0;
}

void pitch() {
    for (int note : {48, 60, 72}) {
        auto e = makeEngine();
        dry(*e);
        const Render out = render(*e, static_cast<int>(kRate), 512, [&](Engine& en, int s, int n) {
            at(0, s, n, [&](int f) { en.midi(f, 0x90, static_cast<std::uint8_t>(note), 127); });
        });
        const double hz = pitchHz(out.l, 4800, 43200);
        const double expected = 261.6256 * std::pow(2.0, (note - 60) / 12.0);
        NOTE("note %d: %.1f Hz (expected %.1f)\n", note, hz, expected);
        CHECK(std::fabs(hz - expected) < expected * 0.01);
    }
}

// Octave offset and detune: before the note, and while it plays (the voice retunes).
void octaveAndDetune() {
    struct Case {
        int oct;
        double hz;
    };
    for (const Case c : {Case{-1, 0.0}, Case{2, 0.0}, Case{0, 50.0}, Case{1, -120.0}, Case{0, -100.0}}) {
        auto e = makeEngine();
        dry(*e);
        e->setParam(param::osc1Oct, c.oct);
        e->setParam(param::osc1Detune, c.hz);
        const Render out = render(*e, static_cast<int>(kRate * 0.4), 512, [&](Engine& en, int s, int n) {
            at(0, s, n, [&](int f) { en.midi(f, 0x90, 60, 127); });
        });
        const double hz = preciseHz(out.l, 9600, 19000); // the first loop pass, past the detune glide
        const double expected = 261.6256 * std::pow(2.0, c.oct) + c.hz;
        NOTE("oct %+d detune %+.0f Hz: %.2f Hz (expected %.2f)\n", c.oct, c.hz, hz, expected);
        CHECK(std::fabs(hz - expected) < expected * 0.001); // 1.7 cents
    }
    // Detune is Hz, not a ratio: +20 Hz on C3, C4 and C5 adds the same 20 Hz to each.
    for (int note : {48, 72}) {
        auto e = makeEngine();
        dry(*e);
        e->setParam(param::osc1Detune, 20.0);
        const Render out = render(*e, static_cast<int>(kRate * 0.4), 512, [&](Engine& en, int s, int n) {
            at(0, s, n, [&](int f) { en.midi(f, 0x90, static_cast<std::uint8_t>(note), 127); });
        });
        const double expected = 261.6256 * std::pow(2.0, (note - 60) / 12.0) + 20.0;
        const double hz = preciseHz(out.l, 9600, 19000);
        NOTE("note %d detune +20 Hz: %.2f Hz (expected %.2f)\n", note, hz, expected);
        CHECK(std::fabs(hz - expected) < expected * 0.001);
    }
    // While the note plays: an octave up halfway through.
    auto e = makeEngine();
    dry(*e);
    const int half = static_cast<int>(kRate * 0.5);
    const Render out = render(*e, static_cast<int>(kRate), 128, [&](Engine& en, int s, int n) {
        at(0, s, n, [&](int f) { en.midi(f, 0x90, 60, 127); });
        at(half, s, n, [&](int) { en.setParam(param::osc1Oct, 1.0); });
    });
    CHECK(std::fabs(pitchHz(out.l, 4800, half) - 261.6256) < 3.0);
    CHECK(std::fabs(pitchHz(out.l, half + 4800, 48000) - 523.2511) < 6.0);
}

// The same events at the same frames give the same samples, whatever the block size.
void blockSizes() {
    auto script = [](Engine& en, int s, int n) {
        at(0, s, n, [&](int f) {
            Transport t;
            t.playing = true;
            t.bpm = 128.0;
            t.beat = 0.0;
            en.transport(t, f);
        });
        at(10, s, n, [&](int f) { en.midi(f, 0x90, 60, 100); });
        at(3000, s, n, [&](int f) { en.midi(f, 0x90, 67, 90); });
        at(7777, s, n, [&](int f) { en.midi(f, 0x90, 64, 80); });
        at(20000, s, n, [&](int f) { en.midi(f, 0x80, 60, 0); });
        at(30001, s, n, [&](int f) { en.midi(f, 0xB0, 123, 0); });
        at(40000, s, n, [&](int f) { en.midi(f, 0x90, 72, 127); });
    };
    auto setup = [](Engine& en) {
        en.setParam(param::lfo1Amp, 1.0);
        en.setParam(param::lfo1Map, 1.0);   // filter position 1
        en.setParam(param::filterDw1, 0.7);
        en.setParam(param::lfo2Amp, 0.8);
        en.setParam(param::lfo2Type, 3.0);  // Rand
        en.setParam(param::lfo2Map, 12.0);  // osc mix
        en.setParam(param::lfo3Amp, 0.5);
        en.setParam(param::lfo3Type, 0.0);  // Tri
        en.setParam(param::lfo3Map, 35.0);  // osc 1 detune
        en.setParam(param::osc2Oct, -1.0);
        en.setParam(param::unisonVoices, 3.0);
        en.setParam(param::unisonValue, 0.4);
        en.setFxOrder(1, kReverb, kDelay, kFilter);
    };
    const int frames = 60000;
    auto reference = makeEngine();
    setup(*reference);
    const Render ref = render(*reference, frames, 4096, script);
    CHECK(rms(ref.l, 0, frames) > 0.01);
    for (int block : {1, 64, 128, 512}) {
        auto e = makeEngine();
        setup(*e);
        const Render out = render(*e, frames, block, script);
        float diff = 0.0f;
        for (int i = 0; i < frames; ++i) {
            diff = std::max({diff, std::fabs(out.l[i] - ref.l[i]), std::fabs(out.r[i] - ref.r[i])});
        }
        if (diff > 1e-6f) {
            NOTE("block %d differs by %.3g\n", block, diff);
        }
        CHECK(diff <= 1e-6f);
    }
}

void allSoundOff() {
    auto e = makeEngine();
    dry(*e);
    const int off = 24000;
    const Render out = render(*e, 48000, 256, [&](Engine& en, int s, int n) {
        for (int k = 0; k < 8; ++k) {
            at(k * 10, s, n, [&](int f) { en.midi(f, 0x90, static_cast<std::uint8_t>(52 + k * 3), 100); });
        }
        at(off, s, n, [&](int f) { en.midi(f, 0xB0, 123, 0); });
        at(off, s, n, [&](int f) { en.midi(f, 0x90, 90, 100); }); // queued after CC 123 at the same frame: dropped
    });
    CHECK(rms(out.l, off - 4800, off) > 0.01);
    const int quiet = off + static_cast<int>(kRate * 0.02);
    CHECK(rms(out.l, quiet, 48000) < 0.001);
    CHECK(e->activeVoices() == 0);
}

void stealing() {
    auto e = makeEngine();
    dry(*e);
    render(*e, 4800, 128, [&](Engine& en, int s, int n) {
        for (int k = 0; k < 9; ++k) {
            at(k * 100, s, n, [&](int f) { en.midi(f, 0x90, static_cast<std::uint8_t>(48 + k), 100); });
        }
    });
    CHECK(e->activeVoices() == 8);
    // The 9th note took the oldest voice: releasing note 48 now leaves 8 voices sounding.
    render(*e, 4800, 128, [&](Engine& en, int s, int n) { at(0, s, n, [&](int f) { en.midi(f, 0x80, 48, 0); }); });
    CHECK(e->activeVoices() == 8);
}

void sustain() {
    auto e = makeEngine();
    dry(*e);
    render(*e, 9600, 128, [&](Engine& en, int s, int n) {
        at(0, s, n, [&](int f) { en.midi(f, 0xB0, 64, 127); });
        at(10, s, n, [&](int f) { en.midi(f, 0x90, 60, 100); });
        at(2000, s, n, [&](int f) { en.midi(f, 0x80, 60, 0); });
    });
    CHECK(e->activeVoices() == 1); // held by the pedal
    render(*e, 9600, 128, [&](Engine& en, int s, int n) { at(0, s, n, [&](int f) { en.midi(f, 0xB0, 64, 0); }); });
    CHECK(e->activeVoices() == 0);
}

void fxOrderAndReset() {
    auto e = makeEngine();
    CHECK(e->fxOrder(0, 0) == kFilter && e->fxOrder(0, 1) == kDelay && e->fxOrder(0, 2) == kReverb);
    CHECK(!e->setFxOrder(0, 0, 0, 1));
    CHECK(!e->setFxOrder(2, 0, 1, 2));
    CHECK(e->setFxOrder(1, kReverb, kFilter, kDelay));
    CHECK(e->fxOrder(1, 0) == kReverb && e->fxOrder(1, 2) == kDelay);

    // Turning osc 2 off and on while a note holds: no click.
    float prev = 0.0f, maxStep = 0.0f;
    const Render out = render(*e, 48000, 128, [&](Engine& en, int s, int n) {
        at(0, s, n, [&](int f) { en.midi(f, 0x90, 60, 100); });
        if (s <= 20000 && 20000 < s + n) {
            en.setParam(param::osc2On, 0.0);
        }
        if (s <= 30000 && 30000 < s + n) {
            en.setParam(param::osc2On, 1.0);
        }
    });
    prev = out.l[14999];
    for (int i = 15000; i < 48000; ++i) {
        maxStep = std::max(maxStep, std::fabs(out.l[i] - prev));
        prev = out.l[i];
    }
    NOTE("osc on/off: largest step %.4f\n", maxStep);
    CHECK(maxStep < 0.08f);
    CHECK(e->tailSeconds() > 0.0);
}

void fuzz() {
    auto e = makeEngine();
    Rng rng(42);
    OutBuffer ob;
    std::vector<float> l(256), r(256);
    bool finite = true;
    float peak = 0.0f;
    for (int block = 0; block < static_cast<int>(10.0 * kRate / 256); ++block) {
        std::fill(l.begin(), l.end(), 0.0f);
        std::fill(r.begin(), r.end(), 0.0f);
        if (rng.next() % 4 == 0) {
            const int index = static_cast<int>(rng.next() % param::count);
            const ParamSpec& p = kParams[index];
            e->setParam(index, p.min + (rng.bipolar() * 0.5 + 0.5) * (p.max - p.min));
        }
        if (rng.next() % 3 == 0) {
            const std::uint8_t note = static_cast<std::uint8_t>(30 + rng.next() % 70);
            const bool on = rng.next() % 2 == 0;
            e->midi(static_cast<int>(rng.next() % 256), on ? 0x90 : 0x80, note, on ? 100 : 0);
        }
        if (rng.next() % 50 == 0) {
            e->setFxOrder(static_cast<int>(rng.next() % 2), 2, 1, 0);
        }
        e->process(256, l.data(), r.data(), ob);
        for (int i = 0; i < 256; ++i) {
            finite = finite && std::isfinite(l[i]) && std::isfinite(r[i]);
            peak = std::max({peak, std::fabs(l[i]), std::fabs(r[i])});
        }
    }
    NOTE("fuzz: peak %.3f\n", peak);
    CHECK(finite);
    CHECK(peak <= 1.0f);
}

// The preset AllInstruments plays (ivan-daw, node n7): both oscillators, every effect on, LFOs on both filters.
// Release shortened to 0.05 (0.41 s) so the tests stay quick.
void allInstruments(Engine& e) {
    struct P {
        int index;
        double value;
    };
    for (const P p : {P{param::filterDw1, 0.5875}, P{param::filterPos1, 0.7125}, P{param::reverbDw1, 0.74375},
                      P{param::reverbFeedback1, 0.375}, P{param::delayDw1, 0.2}, P{param::delayTime1, 0.6923077},
                      P{param::filterDw2, 0.68125}, P{param::filterPos2, 0.275}, P{param::reverbDw2, 0.51875},
                      P{param::reverbFeedback2, 0.2}, P{param::delayDw2, 0.875}, P{param::delayTime2, 0.6485577},
                      P{param::oscMix, 0.5}, P{param::lfo1Amp, 0.65}, P{param::lfo1Time, 0.8236842},
                      P{param::lfo1Type, 2}, P{param::lfo1Map, 1}, P{param::lfo1Sync, 1}, P{param::lfo2Amp, 0.35},
                      P{param::lfo2Time, 0.9424342}, P{param::lfo2Type, 2}, P{param::lfo2Map, 7}, P{param::lfo2Sync, 1},
                      P{param::osc1Attack, 0.3}, P{param::osc1Release, 0.05}, P{param::osc2Attack, 0.3},
                      P{param::osc2Release, 0.05}, P{param::mixType, 1}}) {
        e.setParam(p.index, p.value);
    }
    e.setFxOrder(0, kFilter, kDelay, kReverb);
    e.setFxOrder(1, kFilter, kDelay, kReverb);
}

float maxDiff(const Render& a, const Render& b, int from, int to) {
    float d = 0.0f;
    for (int i = from; i < to; ++i) {
        d = std::max({d, std::fabs(a.l[i] - b.l[i]), std::fabs(a.r[i] - b.r[i])});
    }
    return d;
}

float maxStep(const std::vector<float>& x, int from, int to) {
    float step = 0.0f;
    for (int i = std::max(from, 1); i < to; ++i) {
        step = std::max(step, std::fabs(x[i] - x[i - 1]));
    }
    return step;
}

// Every mix at 0: the chain skips every effect, and the output is the dry voices, the same as with every
// stage running.
void drySkip() {
    auto run = [](bool saving, bool& allSkipped) {
        auto e = makeEngine();
        e->setSaving(saving);
        allInstruments(*e);
        for (int i : {param::filterDw1, param::reverbDw1, param::delayDw1, param::filterDw2, param::reverbDw2,
                      param::delayDw2}) {
            e->setParam(i, 0.0);
        }
        Render out = render(*e, 48000, 128, [&](Engine& en, int s, int n) {
            for (int k = 0; k < 4; ++k) {
                at(k * 7, s, n, [&](int f) { en.midi(f, 0x90, static_cast<std::uint8_t>(55 + k * 4), 100); });
            }
        });
        allSkipped = true;
        for (int osc = 0; osc < Engine::kOscs; ++osc) {
            for (int fx = 0; fx < kEffectCount; ++fx) {
                allSkipped = allSkipped && e->skipped(osc, fx);
            }
        }
        return out;
    };
    bool skipped = false, fullSkipped = true;
    const Render saving = run(true, skipped);
    const Render full = run(false, fullSkipped);
    CHECK(skipped);
    CHECK(!fullSkipped);
    CHECK(rms(saving.l, 4800, 48000) > 0.01);
    const float d = maxDiff(saving, full, 0, 48000);
    NOTE("dry skip: differs from every stage running by %.3g\n", d);
    CHECK(d <= 1e-7f);
}

// A chord with every effect on, released: the reverb and delay tails ring as with every stage running, then
// both buses sleep and the output is exactly 0. A new chord wakes them without a click. Any block size.
void tailsAndSleep() {
    const int off = 48000;
    const int again = 48000 * 40;
    const int frames = again + 48000;
    auto script = [&](Engine& en, int s, int n) {
        for (int k = 0; k < 4; ++k) {
            const auto note = static_cast<std::uint8_t>(55 + k * 4);
            at(k * 7, s, n, [&](int f) { en.midi(f, 0x90, note, 100); });
            at(off + k * 5, s, n, [&](int f) { en.midi(f, 0x80, note, 0); });
            at(again + k * 7, s, n, [&](int f) { en.midi(f, 0x90, note, 100); });
        }
    };
    auto full = makeEngine();
    full->setSaving(false);
    allInstruments(*full);
    const Render ref = render(*full, frames, 4096, script);

    for (int block : {1, 64, 128, 512, 4096}) {
        auto e = makeEngine();
        allInstruments(*e);
        // Up to the second chord (asleep by then), then the rest.
        Render out = render(*e, again, block, script);
        const bool asleep = e->asleep(0) && e->asleep(1) && e->activeVoices() == 0;
        const Render rest =
            render(*e, frames - again, block, [&](Engine& en, int s, int n) { script(en, s + again, n); });
        out.l.insert(out.l.end(), rest.l.begin(), rest.l.end());
        out.r.insert(out.r.end(), rest.r.begin(), rest.r.end());
        CHECK(asleep);
        CHECK(!e->asleep(0) && !e->asleep(1));

        const float d = maxDiff(out, ref, 0, frames);
        int where = 0;
        for (int i = 0; i < frames; ++i) {
            if (std::fabs(out.l[i] - ref.l[i]) == d || std::fabs(out.r[i] - ref.r[i]) == d) {
                where = i;
                break;
            }
        }
        if (d > 2e-6f) {
            NOTE("block %d: largest difference at frame %d\n", block, where);
        }
        float quietAtEnd = 0.0f;
        for (int i = again - 4800; i < again; ++i) {
            quietAtEnd = std::max({quietAtEnd, std::fabs(out.l[i]), std::fabs(out.r[i])});
        }
        if (block == 128) {
            NOTE("tails: rms 0.5 s after note off %.4f (every stage running %.4f), 3 s after %.6f (%.6f)\n",
                 rms(out.l, off + 24000, off + 48000), rms(ref.l, off + 24000, off + 48000),
                 rms(out.l, off + 144000, off + 168000), rms(ref.l, off + 144000, off + 168000));
            NOTE("tails: largest difference from every stage running %.3g, largest step after the wake %.4f\n", d,
                 maxStep(out.l, again, again + 4800));
        }
        CHECK(rms(out.l, off + 24000, off + 48000) > 0.001); // the tail still rings after the release
        CHECK(d <= 2e-6f);                                    // under -114 dB: the sleep only drops silence
        CHECK(quietAtEnd == 0.0f);                            // asleep: exact silence
        CHECK(maxStep(out.l, again, again + 4800) <= maxStep(ref.l, again, again + 4800) + 1e-6f);
    }
}

// An effect whose mix comes back from 0 while a note holds starts from silence and fades in: no click.
void mixWake() {
    auto e = makeEngine();
    allInstruments(*e);
    e->setParam(param::reverbDw1, 0.0);
    e->setParam(param::delayDw1, 0.0);
    const int up = 24000;
    bool skippedBefore = false;
    const Render out = render(*e, 72000, 128, [&](Engine& en, int s, int n) {
        at(0, s, n, [&](int f) { en.midi(f, 0x90, 60, 100); });
        at(up - 128, s, n, [&](int) { skippedBefore = en.skipped(0, kReverb) && en.skipped(0, kDelay); });
        at(up, s, n, [&](int) {
            en.setParam(param::reverbDw1, 1.0);
            en.setParam(param::delayDw1, 0.6);
        });
    });
    CHECK(skippedBefore);
    CHECK(!e->skipped(0, kReverb) && !e->skipped(0, kDelay));
    const float before = maxStep(out.l, up - 4800, up);
    const float after = maxStep(out.l, up, up + 9600);
    NOTE("mix wake: largest step before %.4f, after %.4f\n", before, after);
    CHECK(after < before * 2.0f + 0.01f);
}

// A released voice stops once its envelope reaches 0: the voice count drops to 0 after the release.
void voiceFreeing() {
    auto e = makeEngine();
    allInstruments(*e);
    render(*e, 48000, 128, [&](Engine& en, int s, int n) {
        for (int k = 0; k < 6; ++k) {
            at(k * 3, s, n, [&](int f) { en.midi(f, 0x90, static_cast<std::uint8_t>(50 + k * 3), 100); });
        }
    });
    CHECK(e->activeVoices() == 6);
    render(*e, 48000, 128, [&](Engine& en, int s, int n) {
        for (int k = 0; k < 6; ++k) {
            at(0, s, n, [&](int f) { en.midi(f, 0x80, static_cast<std::uint8_t>(50 + k * 3), 0); });
        }
    });
    CHECK(e->activeVoices() == 0);
}

} // namespace

void engineTests() {
    noteOnOff();
    pitch();
    octaveAndDetune();
    blockSizes();
    allSoundOff();
    stealing();
    sustain();
    fxOrderAndReset();
    fuzz();
    drySkip();
    tailsAndSleep();
    mixWake();
    voiceFreeing();
}
