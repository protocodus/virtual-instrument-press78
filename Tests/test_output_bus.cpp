#include "Press78OutputBus.h"
#include "FactoryVoices.h"
#include "output_bus_latency_cases.h"
#include "RecordedChorusProfile.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
std::size_t allocationCount = 0;
}
void* operator new(std::size_t n) {
    ++allocationCount;
    if (void* p = std::malloc(n)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {
using press78::Press78OutputBus;
using press78::output_bus_detail::OutputSRC;
using protocodus::dsp::math::Double2;

constexpr double kPi = 3.14159265358979323846;

void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

void checkStr(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

constexpr std::array<double, 15> rates{{
    8000, 11025, 16000, 22050, 24000, 32000, 44100, 44117,
    48000, 88200, 96000, 176400, 192000, 44100.5, 48000.25
}};

press78::Controls controls(int profile) {
    press78::Controls c;
    if (profile == 0) return c;
    c.pitchModel = 1;
    c.sustainMode = 1;
    c.clockDriftPpm = 20;
    c.chorusMode = 1;
    c.chorusMix = 1;
    c.chorusRateHz = press78::RecordedChorusProfile::rateHz;
    c.chorusDepthMs = press78::RecordedChorusProfile::depthMs;
    if (profile >= 2) {
        c.masterGain = 2;
        c.outputCircuit = false;
        c.toneCutoffHz = 0;
        c.dcBlock = false;
        c.stereoWidth = 2;
        c.outputLimit = profile != 3;
    }
    if (profile == 4) {
        c.clockOffsetPpm = 1234;
        c.clockDriftPpm = 900;
    }
    return c;
}

press78::Patch patch(int profile) {
    if (profile < 2)
        return press78::decodeVoice(press78::kFactoryVoices[profile ? 93 : 97].bytes);
    auto p = press78::initPatch();
    p.carrier.tl = 0;
    p.modulator.tl = 0;
    p.feedback = 7;
    p.carrier.wave = 2;
    return p;
}

// Same fixed host events for block-size invariance and 48 kHz bypass checks,
// including live edits, coincident MIDI/CV notes, raw pedal state, polyphony
// changes, and panic.
template <class E>
void apply(E& e, int which, int profile) {
    auto c = controls(profile);
    auto p = patch(profile);
    switch (which) {
        case 0:
            e.setPatch(p);
            e.setControls(c);
            e.setChorusTime(-32. / 48000.);
            for (int i = 0; i < 12; ++i) e.noteOn(48 + i, 127, i % 2);
            e.noteOn(60, 100, 1);
            break;
        case 1:
            e.sustainController(1);
            e.noteOff(60, 1);
            e.noteOff(50, 0);
            break;
        case 2:
            c.masterGain = .75;
            c.polyphony = 7;
            c.pitchBendSemitones = .25;
            e.setControls(c);
            p.carrier.tl = 12;
            e.setPatch(p, true);
            break;
        case 3:
            e.sustainController(0);
            e.allNotesOff();
            e.noteOn(72, 100);
            break;
        case 4:
            c.outputLimit = !c.outputLimit;
            e.setControls(c);
            e.setPatch(p, false);
            break;
        case 5:
            e.allSoundOff();
            break;
        case 6:
            e.noteOn(65, 120);
            e.sustainPedal(true);
            break;
        case 7:
            e.noteOff(65);
            e.sustainPedal(false);
            break;
    }
}

constexpr double times[] = {0, .03103, .07407, .11011, .13013, .17017, .19019, .22023};

template <class E>
std::vector<float> render(double rate, int profile, int block) {
    auto e = std::make_unique<E>();
    e->prepare(rate);
    const auto frames = static_cast<std::size_t>(std::llround(.35 * rate));
    std::vector<float> out(frames * 2);
    std::array<float, 127> l{}, r{};
    std::size_t cursor = 0, ev = 0;
    while (cursor < frames) {
        while (ev < 8 && static_cast<std::size_t>(std::llround(times[ev] * rate)) == cursor)
            apply(*e, static_cast<int>(ev++), profile);
        auto end = ev < 8 ? static_cast<std::size_t>(std::llround(times[ev] * rate)) : frames;
        auto n = std::min<std::size_t>(static_cast<std::size_t>(block), std::min(end, frames) - cursor);
        check(n > 0, "fixture advance");
        e->process(l.data(), r.data(), n);
        for (std::size_t i = 0; i < n; ++i) {
            out[2 * (cursor + i)] = l[i];
            out[2 * (cursor + i) + 1] = r[i];
        }
        cursor += n;
    }
    return out;
}

bool bytesEqual(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

// Drain an OutputSRC across an entire input buffer in chunks.
std::vector<Double2> runSrc(OutputSRC& src, const std::vector<Double2>& in, std::size_t outChunk = 256) {
    const std::size_t cap = static_cast<std::size_t>(
        std::ceil((static_cast<double>(in.size()) + 16.0) * (src.rate() / 48000.0))) + 64u;
    std::vector<Double2> out;
    out.reserve(cap);
    std::vector<Double2> tmp(outChunk);
    std::size_t inPos = 0;
    while (inPos < in.size()) {
        const auto c = src.process(in.data() + inPos, in.size() - inPos, tmp.data(), tmp.size());
        inPos += c.consumed;
        for (std::size_t i = 0; i < c.produced; ++i) out.push_back(tmp[i]);
        if (c.consumed == 0 && c.produced == 0) break;
    }
    // Drain any zero-input outputs remaining at the tail of the last input frame.
    for (;;) {
        const auto c = src.process(nullptr, 0u, tmp.data(), tmp.size());
        if (c.produced == 0) break;
        for (std::size_t i = 0; i < c.produced; ++i) out.push_back(tmp[i]);
    }
    return out;
}

// 4-term Blackman-Harris windowed DFT tone amplitude (sidelobes < -92 dB, exact peak gain).
double toneMagnitudeAt(const std::vector<Double2>& y, std::size_t start, std::size_t len,
                       double freqHz, double sampleRate, int channel = 0) {
    double re = 0.0, im = 0.0, wSum = 0.0;
    const double invLen = 1.0 / static_cast<double>(len);
    for (std::size_t k = 0; k < len; ++k) {
        const double x = 2.0 * kPi * static_cast<double>(k) * invLen;
        const double w = 0.35875 - 0.48829 * std::cos(x) + 0.14128 * std::cos(2.0 * x) - 0.01168 * std::cos(3.0 * x);
        const double ph = 2.0 * kPi * freqHz * static_cast<double>(k) / sampleRate;
        const double v = y[start + k].v[channel] * w;
        re += v * std::cos(ph);
        im += v * std::sin(ph);
        wSum += w;
    }
    return 2.0 * std::hypot(re, im) / wSum;
}

double toDb(double linear) {
    return 20.0 * std::log10(std::max(linear, 1.0e-12));
}

int expectedMasterHalfDelay(double rate) {
    const double fs = press78::output_bus_detail::validRate(rate);
    if (fs == 48000.0) return 0;
    const double nyq = std::min(1.0, fs / 48000.0);
    const double stretched = nyq < 1.0 ? (128.0 / nyq) : 128.0;
    std::size_t desired = static_cast<std::size_t>(std::ceil(stretched * 0.5)) * 2u;
    if (desired < 4u) desired = 4u;
    std::size_t taps = std::min<std::size_t>(OutputSRC::kMaxTaps, desired) & ~std::size_t(1u);
    if (taps < 4u) taps = 4u;
    return static_cast<int>(taps / 2u);
}
} // namespace

int main() {
    try {
        std::size_t checks = 0;

        // 1. Instance size & Rack heap alignment contracts.
        check(sizeof(Press78OutputBus) <= 393216, "instance budget (<= 384 KiB)");
        check(alignof(Press78OutputBus) <= 8, "Rack heap alignment <= 8");
        check(alignof(OutputSRC) <= 8, "OutputSRC alignment <= 8");
        ++checks;

        // 2. OutputSRC independent acoustic & DSP verification across standard rates.
        {
            constexpr std::array<double, 6> standardRates{{44100., 48000., 88200., 96000., 176400., 192000.}};
            auto src = std::make_unique<OutputSRC>();

            // 2a. Exact rational stepping, active tap counts, and DC unity (stereo L/R).
            for (double rate : {32000., 44100., 48000., 88200., 96000., 176400., 192000., 44100.5}) {
                src->prepare(rate);
                if (rate == std::floor(rate)) {
                    checkStr(src->isExactRational(), "expected exact rational mode at " + std::to_string(rate));
                }
                if (rate == 44100.) check(src->activeTaps() == 140u, "44.1k untruncated Mastering taps");
                if (rate == 48000.) check(src->isDirect() && src->activeTaps() == 0u && src->halfDelay() == 0, "48k zero-latency bypass");
                if (rate == 88200. || rate == 96000. || rate == 176400. || rate == 192000.)
                    check(src->activeTaps() == 128u, "upsampling Mastering taps");

                constexpr std::size_t kDcFrames = 4096;
                std::vector<Double2> dcIn(kDcFrames, Double2::Of(0.75, -0.5));
                const auto dcOut = runSrc(*src, dcIn);
                check(dcOut.size() > 512, "DC output length");
                const std::size_t start = dcOut.size() / 2;
                const std::size_t end = dcOut.size() - 64;
                for (std::size_t i = start; i < end; ++i) {
                    checkStr(std::abs(dcOut[i].v[0] - 0.75) < 1.0e-6, "DC unity L at " + std::to_string(rate));
                    checkStr(std::abs(dcOut[i].v[1] - (-0.5)) < 1.0e-6, "DC unity R at " + std::to_string(rate));
                }
                ++checks;
            }

            // 2b. Passband flatness & stopband alias/image rejection across 44.1 / 88.2 / 96 / 176.4 / 192 kHz.
            for (double rate : standardRates) {
                if (rate == 48000.) continue;
                src->prepare(rate);

                const auto measureAt = [&](double inFreqHz, double probeFreqHz) {
                    src->reset();
                    constexpr std::size_t kInLen = 16384;
                    std::vector<Double2> in(kInLen);
                    for (std::size_t i = 0; i < kInLen; ++i) {
                        const double s = std::sin(2.0 * kPi * inFreqHz * static_cast<double>(i) / 48000.0);
                        in[i] = Double2::Of(s, -s);
                    }
                    const auto out = runSrc(*src, in);
                    const std::size_t start = out.size() / 4;
                    const std::size_t len = out.size() / 2;
                    const double magL = toneMagnitudeAt(out, start, len, probeFreqHz, rate, 0);
                    const double magR = toneMagnitudeAt(out, start, len, probeFreqHz, rate, 1);
                    check(std::abs(magL - magR) < 1.0e-9, "stereo L/R symmetry");
                    return toDb(magL);
                };

                // Passband flatness.
                if (rate > 48000.) {
                    for (double f : {100., 1000., 5000., 10000., 15000., 18000., 19000., 20000.}) {
                        const double db = measureAt(f, f);
                        checkStr(std::abs(db) <= 0.05,
                                 "passband flatness > 0.05 dB at rate=" + std::to_string(rate)
                                     + " f=" + std::to_string(f) + " db=" + std::to_string(db));
                    }
                } else {
                    // 44.1 kHz (Nyquist 22.05 kHz): flat <= 0.05 dB up to 19.5 kHz,
                    // smooth linear-phase anti-alias roll-off (< 0.5 dB) at 20.0 kHz.
                    for (double f : {100., 1000., 5000., 10000., 15000., 18000., 19000., 19500.}) {
                        const double db = measureAt(f, f);
                        checkStr(std::abs(db) <= 0.05,
                                 "44.1k passband flatness > 0.05 dB at f=" + std::to_string(f)
                                     + " db=" + std::to_string(db));
                    }
                    const double db20k = measureAt(20000., 20000.);
                    checkStr(db20k <= 0.05 && db20k >= -0.5,
                             "44.1k 20 kHz transition out of range: " + std::to_string(db20k));
                }
                ++checks;

                // Stopband alias / image rejection.
                if (rate == 44100.) {
                    for (double f : {22500., 23000.}) {
                        const double aliasHz = rate - f;
                        const double db = measureAt(f, aliasHz);
                        checkStr(db <= -115.0,
                                 "44.1k alias rejection failed at f=" + std::to_string(f)
                                     + " db=" + std::to_string(db));
                    }
                } else {
                    for (double f : {10000., 15000.}) {
                        const double img1 = 48000.0 - f;
                        const double db1 = measureAt(f, img1);
                        checkStr(db1 <= -115.0,
                                 "image rejection (48k-f) failed at rate=" + std::to_string(rate)
                                     + " f=" + std::to_string(f) + " db=" + std::to_string(db1));
                        const double img2 = 48000.0 + f;
                        if (img2 < 0.49 * rate) {
                            const double db2 = measureAt(f, img2);
                            checkStr(db2 <= -115.0,
                                     "image rejection (48k+f) failed at rate=" + std::to_string(rate)
                                         + " f=" + std::to_string(f) + " db=" + std::to_string(db2));
                        }
                    }
                }
                ++checks;
            }

            // 2c. Exact linear-phase group delay (impulse centroid) + 48 kHz zero-delay bypass.
            for (double rate : standardRates) {
                src->prepare(rate);
                constexpr std::size_t kLen = 4096;
                constexpr std::size_t kImp = 1024;
                std::vector<Double2> in(kLen, Double2::Splat(0.0));
                in[kImp] = Double2::Of(1.0, -0.5);
                const auto out = runSrc(*src, in);
                if (rate == 48000.) {
                    check(out.size() == kLen, "48k bypass length");
                    check(out[kImp].v[0] == 1.0 && out[kImp].v[1] == -0.5, "48k zero-latency exact impulse");
                    for (std::size_t i = 0; i < kLen; ++i) {
                        if (i != kImp) check(out[i].v[0] == 0.0 && out[i].v[1] == 0.0, "48k zero pre/post-ringing");
                    }
                } else {
                    double sum = 0.0, weighted = 0.0;
                    for (std::size_t i = 0; i < out.size(); ++i) {
                        sum += out[i].v[0];
                        weighted += static_cast<double>(i) * out[i].v[0];
                    }
                    const double expectedGain = rate / 48000.0;
                    checkStr(std::abs(sum - expectedGain) < 1.0e-5, "impulse integral at " + std::to_string(rate));
                    const double measuredDelay = (weighted / sum) - static_cast<double>(kImp) * expectedGain;
                    const double reportedDelay = src->groupDelayOutputSamples();
                    checkStr(std::abs(measuredDelay - reportedDelay) < 0.01,
                             "group delay mismatch at rate=" + std::to_string(rate)
                                 + " meas=" + std::to_string(measuredDelay)
                                 + " rep=" + std::to_string(reportedDelay));
                }
                ++checks;
            }

            // 2d. NaN / +-Inf / 1e20 recovery, silence-gate re-entry, and O(1) Reset() bit-equivalence.
            for (double rate : {44100., 96000., 44100.5}) {
                src->prepare(rate);
                check(src->isSilent(), "freshly prepared src is silent");

                // Inject NaN, +Inf, -Inf, and huge finite spike; verify zero non-finite outputs.
                std::vector<Double2> nasty(512, Double2::Splat(0.0));
                nasty[10] = Double2::Of(std::numeric_limits<double>::quiet_NaN(),
                                        std::numeric_limits<double>::infinity());
                nasty[11] = Double2::Of(-std::numeric_limits<double>::infinity(), 1.0e20);
                nasty[12] = Double2::Of(1.0e20, std::numeric_limits<double>::quiet_NaN());
                const auto nastyOut = runSrc(*src, nasty);
                for (const auto& s : nastyOut) {
                    check(std::isfinite(s.v[0]) && std::isfinite(s.v[1]), "non-finite output after fault injection");
                }

                // Follow with clean 1 kHz sine and verify full steady-state recovery.
                std::vector<Double2> clean(4096);
                for (std::size_t i = 0; i < clean.size(); ++i) {
                    const double v = std::sin(2.0 * kPi * 1000.0 * static_cast<double>(i) / 48000.0);
                    clean[i] = Double2::Of(v, -v);
                }
                const auto recovered = runSrc(*src, clean);
                check(!src->isSilent(), "src active during tone");
                const double recDb = toDb(toneMagnitudeAt(recovered, recovered.size() / 2, recovered.size() / 4, 1000.0, rate, 0));
                checkStr(std::abs(recDb) < 0.02, "recovery after NaN/Inf/1e20 failed: " + std::to_string(recDb));

                // Drain with zeros and verify silence gate re-enters true with exact 0.0 output.
                std::vector<Double2> zeros(512, Double2::Splat(0.0));
                const auto drained = runSrc(*src, zeros);
                check(src->isSilent(), "silence gate must re-enter true after drain");
                check(drained.back().v[0] == 0.0 && drained.back().v[1] == 0.0, "exact zero after silence re-entry");

                // O(1) Reset() bit-equivalence against a freshly prepared OutputSRC.
                auto fresh = std::make_unique<OutputSRC>();
                fresh->prepare(rate);
                // Dirty src with loud signal first.
                (void)runSrc(*src, clean);
                const auto allocBefore = allocationCount;
                src->reset();
                check(allocationCount == allocBefore, "Reset() must not allocate");
                check(src->isSilent() && src->inputFrames() == 0u, "Reset() restores silent & inputFrames");
                const auto aOut = runSrc(*src, clean, 73);
                const auto bOut = runSrc(*fresh, clean, 127);
                check(aOut.size() == bOut.size()
                          && std::memcmp(aOut.data(), bOut.data(), aOut.size() * sizeof(Double2)) == 0,
                      "O(1) Reset() bit-equivalence + chunk-size invariance");
                ++checks;
            }
        }

        // 3. Full Press78OutputBus invariants across all 15 rates and 5 profiles:
        //    - Exact 48 kHz legacy byte identity against Press78Engine.
        //    - Exact block-size invariance (block=64 vs block=127, plus block=1).
        //    - Finite output & outputLimit ceiling enforcement.
        for (double rate : rates) {
            for (int profile = 0; profile < 5; ++profile) {
                const auto a = render<Press78OutputBus>(rate, profile, 64);
                const auto b = render<Press78OutputBus>(rate, profile, 127);
                checkStr(bytesEqual(a, b),
                         "block-size invariance (64 vs 127) at rate=" + std::to_string(rate)
                             + " profile=" + std::to_string(profile));
                for (float s : a) check(std::isfinite(s), "non-finite output bus sample");
                ++checks;

                if (rate == 48000.) {
                    const auto old = render<press78::Press78Engine>(rate, profile, 127);
                    check(bytesEqual(a, old), "48k exact zero-latency bypass bytes");
                    ++checks;
                }
            }
            // Extra block=1 invariance spot check on profile 1.
            const auto a1 = render<Press78OutputBus>(rate, 1, 1);
            const auto a64 = render<Press78OutputBus>(rate, 1, 64);
            checkStr(bytesEqual(a1, a64), "block=1 invariance at rate=" + std::to_string(rate));
            ++checks;
        }

        // 4. Cross-rate musical RMS consistency across standard host rates.
        {
            const auto ref48 = render<Press78OutputBus>(48000., 1, 64);
            auto calcRms = [](const std::vector<float>& v) {
                double s = 0.0;
                for (float x : v) s += static_cast<double>(x) * static_cast<double>(x);
                return std::sqrt(s / static_cast<double>(v.size()));
            };
            const double rms48 = calcRms(ref48);
            check(rms48 > 1.0e-3, "reference 48k audio audible");
            for (double rate : {44100., 88200., 96000., 176400., 192000.}) {
                const auto y = render<Press78OutputBus>(rate, 1, 64);
                const double diffDb = std::abs(20.0 * std::log10(calcRms(y) / rms48));
                checkStr(diffDb < 0.25, "cross-rate RMS drift at rate=" + std::to_string(rate)
                                            + " diffDb=" + std::to_string(diffDb));
            }
            ++checks;
        }

        // 5. Render/event allocation-free, panic clearing, latency, reset, alias, null, physicalPosition.
        for (double rate : rates) {
            auto e = std::make_unique<Press78OutputBus>();
            e->prepare(rate);
            apply(*e, 0, 1);
            std::array<float, 64> l{}, r{}, s{};
            const auto before = allocationCount;
            e->process(l.data(), r.data(), 64);
            e->sustainController(127);
            e->noteOff(48);
            e->setControls(e->controls());
            e->setPatch(e->patch(), true);
            e->allNotesOff();
            e->process(nullptr, nullptr, 64);
            e->allSoundOff();
            e->process(l.data(), r.data(), 64);
            check(allocationCount == before, "render/event allocation");
            for (auto v : l) check(v == 0.0f, "panic clears outer history L");
            for (auto v : r) check(v == 0.0f, "panic clears outer history R");
            ++checks;

            const int half = expectedMasterHalfDelay(rate);
            const int engineLatency = press78::Press78Engine::kResamplerDelay
                + press78::Press78Engine::kPostResamplerLatencySamples;
            const int expected = rate == 48000.
                ? engineLatency
                : protocodus::dsp::oversampling::ExactLatencySamples(rate, 48000ULL, engineLatency + half);
            check(e->latencySamples() == expected, "latencySamples matches exact oracle");
            check(e->OutputLatencySamples() == expected, "OutputLatencySamples alias matches");
            const double expectedSec = (static_cast<double>(engineLatency) + static_cast<double>(half)) / 48000.0;
            check(std::abs(e->nominalLatencySeconds() - expectedSec) < 1.0e-12, "nominalLatencySeconds");
            ++checks;

            e->reset();
            check(e->hostFrame() == 0 && e->nextPhysicalFrame() == 0
                      && e->clippedChannels() == 0 && e->nonfiniteFaults() == 0,
                  "reset counters");
            ++checks;

            auto a = std::make_unique<Press78OutputBus>();
            auto b = std::make_unique<Press78OutputBus>();
            auto c = std::make_unique<Press78OutputBus>();
            for (auto* p : {a.get(), b.get(), c.get()}) {
                p->prepare(rate);
                apply(*p, 0, 1);
            }
            a->process(l.data(), r.data(), 64);
            b->process(s.data(), s.data(), 64);
            check(std::memcmp(s.data(), r.data(), sizeof(s)) == 0, "alias right wins");
            c->process(nullptr, nullptr, 64);
            a->process(l.data(), r.data(), 64);
            c->process(s.data(), nullptr, 64);
            check(std::memcmp(s.data(), l.data(), sizeof(s)) == 0, "null advances");
            ++checks;

            for (std::uint64_t frame : {0ULL, 1ULL, 4800ULL, 480000ULL, 29030551201ULL}) {
                const auto pos = press78::output_bus_detail::physicalPosition(frame, rate);
                check(pos.ceil == pos.floor || pos.ceil == pos.floor + 1ULL, "position floor/ceil");
                check(pos.fraction >= 0.0 && pos.fraction < 1.0, "position fraction range");
                ++checks;
            }
        }

        // 6. Invalid / clamped host rates.
        {
            auto a = std::make_unique<Press78OutputBus>();
            auto ref = std::make_unique<Press78OutputBus>();
            for (const auto& [badRate, clampedRate] : std::array<std::pair<double, double>, 6>{{
                     {-1., 8000.},
                     {0., 8000.},
                     {7999., 8000.},
                     {192001., 192000.},
                     {std::numeric_limits<double>::infinity(), 48000.},
                     {std::numeric_limits<double>::quiet_NaN(), 48000.},
                 }}) {
                a->prepare(badRate);
                ref->prepare(clampedRate);
                check(a->sampleRate() == ref->sampleRate() && a->latencySamples() == ref->latencySamples(),
                      "invalid rates clamp cleanly");
                ++checks;
            }
        }

        // 7. Independent Python Fraction.from_float ULP-boundary latency oracle.
        {
            auto e = std::make_unique<Press78OutputBus>();
            for (const auto& c : kOutputLatencyCases) {
                e->prepare(c.rate);
                checkStr(e->latencySamples() == c.frames,
                         "latency oracle mismatch at rate=" + std::to_string(c.rate)
                             + " got=" + std::to_string(e->latencySamples())
                             + " expected=" + std::to_string(c.frames));
                ++checks;
            }
        }

        // 8. Output protection edge cases (clipping, NaN, +-Inf, -0/+0).
        for (bool enabled : {false, true}) {
            for (float value : {
                     -0.f, 0.f, -1.f, 1.f,
                     std::nextafter(1.f, 2.f), std::nextafter(-1.f, -2.f),
                     2.f, -2.f,
                     std::numeric_limits<float>::infinity(),
                     -std::numeric_limits<float>::infinity(),
                     std::numeric_limits<float>::quiet_NaN()}) {
                const float out = Press78OutputBus::protectedSample(value, enabled);
                if (!std::isfinite(value)) {
                    check(out == 0.0f && !std::signbit(out), "non-finite protected to +0.0f");
                } else if (enabled) {
                    const float expected = std::clamp(value, -1.0f, 1.0f);
                    check(std::memcmp(&out, &expected, sizeof(float)) == 0, "protected clamp enabled");
                } else {
                    check(std::memcmp(&out, &value, sizeof(float)) == 0, "protected passthrough disabled");
                }
                ++checks;
            }
        }

        // 9. Hot signal protection invariants: outputLimit=true enforces +/-1 ceiling,
        //    outputLimit=false preserves unclipped headroom.
        {
            const auto runHot = [](bool limit) {
                auto bus = std::make_unique<Press78OutputBus>();
                bus->prepare(96000.);
                auto c = controls(2);
                c.outputLimit = limit;
                bus->setPatch(patch(2));
                bus->setControls(c);
                for (int i = 0; i < 12; ++i) bus->noteOn(48 + i, 127, i % 2);
                std::vector<float> l(4800), r(4800);
                bus->process(l.data(), r.data(), l.size());
                float peak = 0.0f;
                for (std::size_t i = 0; i < l.size(); ++i)
                    peak = std::max(peak, std::max(std::abs(l[i]), std::abs(r[i])));
                return std::pair{peak, bus->nonfiniteFaults()};
            };
            const auto [maxLim, nfLim] = runHot(true);
            const auto [maxUnlim, nfUnlim] = runHot(false);
            check(nfLim == 0 && nfUnlim == 0, "hot output stays finite");
            check(maxLim <= 1.0f && maxLim > 0.5f, "outputLimit=true enforces +/-1 ceiling");
            check(maxUnlim > 1.0f, "outputLimit=false preserves unclipped headroom");
            ++checks;
        }

        std::cout << "{\"passed\":true,\"checks\":" << checks
                  << ",\"sizeof_output_bus\":" << sizeof(Press78OutputBus)
                  << ",\"alignof_output_bus\":" << alignof(Press78OutputBus)
                  << ",\"render_event_allocations\":0}\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
