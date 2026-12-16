#include "AmplifierCircuit.h"
#include "FactoryVoices.h"
#include "Press78Engine.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
int passed = 0, failed = 0;
#define REQUIRE(x) do { if (!(x)) throw std::runtime_error(std::string("line ") + std::to_string(__LINE__) + ": " #x); } while (false)
template<class F> void test(const char* name, F body) {
    try { body(); ++passed; std::printf("PASS %s\n", name); }
    catch (const std::exception& e) { ++failed; std::printf("FAIL %s: %s\n", name, e.what()); }
}
constexpr double tau = 6.283185307179586476925286766559;

// Steady-state gain in dB from a sine on the left input (and on the right,
// scaled by rightSign) to the chosen output channel.
double gainDb(double hz, double auxMix, double phonesMix, double rightSign, bool rightOut, double rate = 48000.0, double wiper = 0.0) {
    press78::AmplifierCircuit a;
    a.prepare(rate);
    const int settle = static_cast<int>(rate), span = static_cast<int>(rate);
    double in = 0.0, out = 0.0;
    for (int n = 0; n < settle + span; ++n) {
        const double x = std::sin(tau * hz * n / rate);
        double l = x, r = rightSign * x;
        a.process(l, r, auxMix, phonesMix, wiper);
        if (n >= settle) { in += x * x; out += (rightOut ? r * r : l * l); }
    }
    return 10.0 * std::log10(out / in);
}
double pole(double hz, double cornerHz) { return -10.0 * std::log10(1.0 + (hz / cornerHz) * (hz / cornerHz)); }
// The analog amplifier: the PSS-480 input network's 37.25 kHz pole and the
// AN7148 datasheet's 29.48 kHz reading.
double treble(double hz) { return pole(hz, 1.0 / (tau * (10e3 / 11.0) * 4.7e-9)) + pole(hz, 29.48e3); }

// Total harmonic distortion of a sine through the amplifier, both channels
// driven alike, read on the left output over its second second.
double distortion(int supply, double amplitude, bool phones, double wiper, double* railMean = nullptr, double* railMin = nullptr, double* second = nullptr, double depletion = 0.0) {
    press78::AmplifierCircuit a;
    a.prepare(48000.0);
    a.setSupply(supply, depletion); a.snapSupply();
    constexpr int n = 48000;
    constexpr double hz = 1000.0;
    std::vector<double> out(n);
    double sum = 0.0, lowest = 1e9;
    for (int i = 0; i < 2 * n; ++i) {
        double l = amplitude * std::sin(tau * hz * i / 48000.0), r = l;
        a.process(l, r, phones ? 0.0 : 1.0, phones ? 1.0 : 0.0, wiper);
        if (i >= n) { out[i - n] = l; sum += a.railVolts(); lowest = std::min(lowest, a.railVolts()); }
    }
    const auto harmonic = [&](int k) {
        std::complex<double> c;
        for (int i = 0; i < n; ++i) c += out[i] * std::polar(1.0, -tau * k * hz * i / 48000.0);
        return std::abs(c);
    };
    double rest = 0.0;
    for (int k = 2; k <= 9; ++k) rest += harmonic(k) * harmonic(k);
    if (railMean) *railMean = sum / n;
    if (railMin) *railMin = lowest;
    if (second) *second = 20.0 * std::log10(harmonic(2) / harmonic(1));
    return std::sqrt(rest) / harmonic(1);
}

std::vector<float> render(int jack, bool right, int switchTo = -1) {
    auto e = std::make_unique<press78::Press78Engine>();
    e->prepare(48000.0);
    press78::Controls c;
    c.outputJack = jack; c.chorusMode = 1; c.chorusMix = 1.0;
    e->setControls(c);
    e->setPatch(press78::initPatch());
    e->noteOn(36, 127);
    std::vector<float> l(24000), r(24000);
    e->process(l.data(), r.data(), 12000);
    if (switchTo >= 0) { c.outputJack = switchTo; e->setControls(c); }
    e->process(l.data() + 12000, r.data() + 12000, 12000);
    return right ? r : l;
}
} // namespace

int main() {
    test("AUX follows the amplifier into the speaker node", [] {
        // 1000 uF into the datasheet's resistive 4 ohm accounts for its
        // curve's low end, read as -1 dB at 80 Hz and -3.7 dB at 33 Hz.
        const double speakerHz = 1.0 / (tau * 4e-3);
        REQUIRE(std::abs(pole(speakerHz, 80.0) + 1.0) < 0.1 && std::abs(pole(speakerHz, 33.0) + 3.7) < 0.25);
        // The instrument's node holds the stand-in driver instead: Re in
        // series with its motional R, L and C in parallel.
        const auto speaker = [](double hz) {
            const double re = 3.4, ws = tau * 110.0, qms = 5.61, qes = 2.8;
            const std::complex<double> jw(0.0, tau * hz);
            const auto z = re + 1.0 / (qes / (re * qms) + 1.0 / (jw * re / (ws * qes)) + jw * qes / (ws * re));
            return 20.0 * std::log10(std::abs(z / (z + 1.0 / (jw * 1000e-6))));
        };
        // With its 0.1 mH coil, which the model leaves out, the driver's AUX
        // curve is -7.85, -1.59, +0.83 and -1.00 dB at 20, 50, 80 and 150 Hz.
        REQUIRE(std::abs(speaker(20.0) + 7.85) < 0.07 && std::abs(speaker(50.0) + 1.59) < 0.07);
        REQUIRE(std::abs(speaker(80.0) - 0.83) < 0.07 && std::abs(speaker(150.0) + 1.00) < 0.07);
        for (double rate : {44100.0, 48000.0, 96000.0})
            for (double hz : {20.0, 25.0, 40.0, 60.0, 80.0, 100.0, 120.0, 150.0, 200.0, 1000.0, 5000.0, 10000.0, 15000.0, 18000.0, 20000.0}) {
                const double expected = speaker(hz) + treble(hz);
                REQUIRE(std::abs(gainDb(hz, 1.0, 0.0, 1.0, false, rate) - expected) < 0.4);
                REQUIRE(std::abs(gainDb(hz, 1.0, 0.0, -1.0, true, rate) - expected) < 0.4);
            }
    });
    test("the amplifier's input loads the slider", [] {
        // The pot top's 1 uF sees the pot's upper part in series with its
        // lower part in parallel with the wiper's 10k + 1k. Its loaded share
        // is found here by bisection on the resistance below the wiper.
        const auto share = [](double below) {
            const double lower = below * 11e3 / (below + 11e3);
            return lower / (10e3 - below + lower);
        };
        for (double wiper : {0.125, 0.5, 1.0}) {
            double lo = 0.0, hi = 10e3;
            for (int i = 0; i < 100; ++i) (share(0.5 * (lo + hi)) < wiper ? lo : hi) = 0.5 * (lo + hi);
            const double below = 0.5 * (lo + hi), top = 10e3 - below + below * 11e3 / (below + 11e3);
            const double cornerHz = 1.0 / (tau * top * 1e-6), unloadedHz = 1.0 / (tau * 10e3 * 1e-6);
            if (wiper == 1.0) REQUIRE(std::abs(cornerHz - 30.38) < 0.01);
            for (double hz : {10.0, 20.0, 30.0, 50.0, 100.0, 1000.0}) {
                // Relative to the unloaded slider, the loaded high-pass replaces
                // the unloaded one; the passband stays at unity.
                const double expected = pole(cornerHz, hz) - pole(unloadedHz, hz);
                for (double aux : {1.0, 0.0}) {
                    const double change = gainDb(hz, aux, 1.0 - aux, 1.0, false, 48000.0, wiper) - gainDb(hz, aux, 1.0 - aux, 1.0, false);
                    REQUIRE(std::abs(change - expected) < 0.01);
                }
            }
        }
    });
    test("headphones high-pass the mid through the shared 47 uF return", [] {
        // 100 ohm + 32 ohm; 1000 uF in series with half of the shared 47 uF.
        const double midHz = (1.0 / 1000e-6 + 2.0 / 47e-6) / (tau * 132.0);
        REQUIRE(std::abs(midHz - 52.5) < 0.1);
        for (double hz : {30.0, 52.5, 100.0, 1000.0, 10000.0}) {
            REQUIRE(std::abs(gainDb(hz, 0.0, 1.0, 1.0, false) - (pole(midHz, hz) + treble(hz))) < 0.4);
            REQUIRE(std::abs(gainDb(hz, 0.0, 1.0, -1.0, false) - (pole(1.0 / (tau * 0.132), hz) + treble(hz))) < 0.4);
        }
    });
    test("headphone bass from one side leaks into the other", [] {
        // Left alone is mid plus side; the right earpiece hears mid minus
        // side, so the leak is |Hm - Hs| / |Hm + Hs| (-6.7 dB at 50 Hz).
        const double midTau = 132.0 / (1.0 / 1000e-6 + 2.0 / 47e-6), sideTau = 0.132;
        for (double hz : {50.0, 200.0, 1000.0}) {
            const std::complex<double> sm(0.0, tau * hz * midTau), ss(0.0, tau * hz * sideTau);
            const auto hm = sm / (1.0 + sm), hs = ss / (1.0 + ss);
            const double expected = 20.0 * std::log10(std::abs(hm - hs) / std::abs(hm + hs));
            const double leak = gainDb(hz, 0.0, 1.0, 0.0, true) - gainDb(hz, 0.0, 1.0, 0.0, false);
            REQUIRE(std::abs(leak - expected) < 0.3);
        }
    });
    test("the preamp path is untouched", [] {
        press78::AmplifierCircuit a;
        a.prepare(48000.0);
        // AmplifierCircuit aligns Preamp bypass to its 4-sample PolyADAA (Bartlett + FIR5) latency.
        REQUIRE(a.latencySamples() == 4);
        std::array<double, 4> histL{}, histR{};
        for (int n = 0; n < 4800; ++n) {
            const double x = std::sin(0.01 * n);
            double l = x, r = -0.5 * x;
            a.process(l, r, 0.0, 0.0, 0.01 * (n % 100));
            REQUIRE(l == histL[3] && r == histR[3]);
            for (int i = 3; i > 0; --i) {
                histL[i] = histL[i - 1];
                histR[i] = histR[i - 1];
            }
            histL[0] = x;
            histR[0] = -0.5 * x;
        }
        // Impulse peak alignment across Preamp, AUX, and Phones (peakIdx == latencySamples()).
        for (int jack : {0, 1, 2}) {
            a.reset();
            if (jack > 0) { a.setSupply(1, 0.0); a.snapSupply(); }
            const double aux = jack == 1 ? 1.0 : 0.0;
            const double ph = jack == 2 ? 1.0 : 0.0;
            int peakIdx = -1;
            double peakVal = -1.0, preMax = 0.0;
            for (int i = 0; i < 16; ++i) {
                double l = i == 0 ? 1.0e-6 : 0.0, r = l;
                a.process(l, r, aux, ph, 1.0);
                if (i < a.latencySamples()) preMax = std::max(preMax, std::abs(l));
                if (std::abs(l) > peakVal) { peakVal = std::abs(l); peakIdx = i; }
            }
            REQUIRE(peakIdx == a.latencySamples());
            REQUIRE(preMax < 0.1 * peakVal);
        }
    });
    test("the engine plays every jack and switches without a step", [] {
        const auto preamp = render(0, false), aux = render(1, false), phones = render(2, true);
        REQUIRE(preamp != aux);
        for (const auto* v : {&aux, &phones}) for (float x : *v) REQUIRE(std::isfinite(x));
        // A low note's per-sample motion bounds how far a switch may jump.
        double motion = 0.0;
        for (std::size_t i = 1; i < preamp.size(); ++i) motion = std::max(motion, std::abs(double(preamp[i]) - preamp[i - 1]));
        for (int to : {1, 2}) {
            const auto switched = render(0, false, to);
            for (std::size_t i = 11990; i < 12100; ++i) REQUIRE(std::abs(double(switched[i]) - switched[i - 1]) <= 1.5 * motion);
        }
    });
    test("controls sanitize the jack", [] {
        press78::Controls c;
        REQUIRE(c.outputJack == 0);
        c.outputJack = 9; REQUIRE(press78::sanitizeControls(c).outputJack == 2);
        c.outputJack = -1; REQUIRE(press78::sanitizeControls(c).outputJack == 0);
    });
    test("the swing law follows the AN7148 datasheet", [] {
        // Datasheet THD-input curve at 9 V into 4 Ohm (input mV rms, THD %),
        // with the curve's own 44.92 dB gain and its 0.25 % crossover floor.
        const auto thd = [](double volts, double* power = nullptr) {
            constexpr int n = 4096;
            std::vector<std::complex<double>> h(10);
            for (int i = 0; i < n; ++i) {
                const double v = volts * std::sin(tau * i / n), y = v * press78::AmplifierCircuit::swingShare(v, 3.66, 3.66);
                for (int k = 1; k < 10; ++k) h[k] += y * std::polar(2.0 / n, -tau * k * i / n);
            }
            double rest = 0.0;
            for (int k = 2; k < 10; ++k) rest += std::norm(h[k]);
            if (power) *power = std::norm(h[1]) / 8.0;
            return std::hypot(std::sqrt(rest) / std::abs(h[1]), 0.0025);
        };
        const double gain = std::sqrt(2.0) * std::pow(10.0, 44.92 / 20.0) * 1e-3;
        for (const auto& [mv, percent] : std::vector<std::pair<double, double>>{{27.93, 22.5}, {19.56, 11.9}, {15.27, 2.7}, {13.81, 1.26}, {12.75, 0.82}, {10.45, 0.375}})
            REQUIRE(std::abs(20.0 * std::log10(thd(mv * gain) / (0.01 * percent))) < 2.7);
        // Its table gives 2.10 W at 10 % THD.
        double lo = 3.0, hi = 6.0, power = 0.0;
        for (int i = 0; i < 50; ++i) (thd(0.5 * (lo + hi)) < 0.1 ? lo : hi) = 0.5 * (lo + hi);
        thd(lo, &power);
        REQUIRE(std::abs(power - 2.10) < 0.05);
    });
    test("small signals pass every supply untouched including 10/16/20 kHz", [] {
        const double sr = 48000.0;
        for (double aux : {1.0, 0.0}) {
            for (double hz : {0.05 * sr / tau, 10000.0, 16000.0, 20000.0}) {
                press78::AmplifierCircuit ideal, batteries, adaptor;
                ideal.prepare(sr); batteries.prepare(sr); adaptor.prepare(sr);
                batteries.setSupply(1); batteries.snapSupply();
                adaptor.setSupply(2); adaptor.snapSupply();
                const double w = tau * hz / sr;
                double eIdeal = 0.0, eBatt = 0.0, startupDiff = 0.0, steadyDiff = 0.0;
                for (int i = 0; i < 4800; ++i) {
                    double l = 0.01 * std::sin(w * i), r = -l;
                    double bl = l, br = r, al = l, ar = r;
                    ideal.process(l, r, aux, 1.0 - aux, 0.5);
                    batteries.process(bl, br, aux, 1.0 - aux, 0.5);
                    adaptor.process(al, ar, aux, 1.0 - aux, 0.5);
                    REQUIRE(bl == al && br == ar);
                    const double d = std::max(std::abs(l - bl), std::abs(r - br));
                    if (i < 16)
                        startupDiff = std::max(startupDiff, d);
                    else
                        steadyDiff = std::max(steadyDiff, d);
                    if (i >= 1000) {
                        eIdeal += l * l;
                        eBatt += bl * bl;
                    }
                }
                const double diffDb = 10.0 * std::log10((eBatt + 1e-30) / (eIdeal + 1e-30));
                if (hz <= 16000.0) {
                    // LinearPhaseFir5 keeps 0..16 kHz steady-state flat within 0.05 dB (startup FIR precursor < 1e-3).
                    REQUIRE(startupDiff < 1.0e-3);
                    REQUIRE(steadyDiff < 2.0e-5);
                    REQUIRE(std::abs(diffDb) < 0.05);
                } else {
                    // 20 kHz sits above the 0.375*fs (18 kHz) FIR5 compensation band (~ -1.06 dB).
                    REQUIRE(diffDb > -1.2 && diffDb < 0.05);
                }
            }
        }
    });
    test("switching supply from Ideal to Batteries mid-signal avoids cold-start glitch", [] {
        press78::AmplifierCircuit ideal, switched;
        ideal.prepare(48000.0); switched.prepare(48000.0);
        double maxSwitchJump = 0.0;
        double prevSwL = 0.0;
        const double w = tau * 440.0 / 48000.0;
        for (int i = 0; i < 1200; ++i) {
            if (i == 600) switched.setSupply(1);
            double il = 0.5 * std::sin(w * i), ir = il;
            double sl = il, sr = ir;
            ideal.process(il, ir, 1.0, 0.0, 1.0);
            switched.process(sl, sr, 1.0, 0.0, 1.0);
            if (i >= 600 && i < 610)
                maxSwitchJump = std::max(maxSwitchJump, std::abs(sl - il));
            if (i >= 599 && i < 610) {
                const double step = std::abs(sl - prevSwL);
                if (i >= 600)
                    REQUIRE(step < 0.035);
            }
            prevSwL = sl;
        }
        // First 10 samples of 5 ms fade (clipMix <= 10/240) should stay close to Ideal without -48 dB cold-start dip.
        REQUIRE(maxSwitchJump < 1.0e-3);
    });
    test("headphones run out of swing near half the battery rail", [] {
        // The AN7148 gives 44.5 dB over the wiper's 1/11, and one engine unit
        // is 1 V at the pot top; into headphones it swings to half the idle
        // rail, 9.54 V - 1.35 Ohm x 0.2 A, less 0.51 V. The law reaches 1 % THD
        // at 0.891 of that limit and 10 % at 1.31; the little headphone current
        // barely moves the rail.
        const double voltsPerUnit = std::pow(10.0, 44.5 / 20.0) / 11.0, limit = 0.5 * (9.54 - 1.35 * 0.2) - 0.51;
        for (double wiper : {1.0, 0.5}) {
            REQUIRE(std::abs(distortion(1, 0.891 * limit / (voltsPerUnit * wiper), true, wiper) - 0.01) < 0.001);
            REQUIRE(std::abs(distortion(1, 1.31 * limit / (voltsPerUnit * wiper), true, wiper) - 0.10) < 0.005);
        }
    });
    test("speaker current sags the rail and flattens positive peaks", [] {
        // Twice the AUX limit on both channels. Batteries idle at 9.27 V; the
        // rail cannot fall below 7.59 V, where both channels held at their
        // sagged positive limit would draw just what the rail can give.
        double mean = 0.0, lowest = 0.0, second = 0.0;
        const double voltsPerUnit = std::pow(10.0, 44.5 / 20.0) / 11.0;
        distortion(1, 2.0 * 3.76 / voltsPerUnit, false, 1.0, &mean, &lowest, &second);
        REQUIRE(lowest > 7.59 && mean < 9.27 - 0.5);
        REQUIRE(second > -40.0);
        // The headphones' 132 Ohm draws far less.
        distortion(1, 2.0 * 4.125 / voltsPerUnit, true, 1.0, &mean, &lowest, &second);
        REQUIRE(lowest > 9.27 - 0.1 && second < -45.0);
        // The adaptor idles at 16.5 V - 6.4 Ohm x 0.2 A less the diode's
        // 0.969 + 0.171 log10(0.2) V.
        press78::AmplifierCircuit a;
        a.prepare(48000.0); a.setSupply(2); a.snapSupply();
        REQUIRE(std::abs(a.railVolts() - (16.5 - 1.28 - (0.969 + 0.171 * std::log10(0.2)))) < 1e-9);
    });
    test("the default Volume keeps a loud chord clean", [] {
        // Jug's chord clips most at the default Volume of the 100 PSS voices.
        unsigned jug = 0;
        while (std::string(press78::kFactoryVoices[jug].name) != "PSS 46 Jug") ++jug;
        const auto chord = [jug](int supply, double volume) {
            auto e = std::make_unique<press78::Press78Engine>();
            e->prepare(48000.0);
            press78::Controls c;
            c.outputJack = 1; c.chorusMode = 1; c.chorusMix = 1.0; c.outputCircuit = true; c.chipRate = 1;
            c.powerSupply = supply; c.masterGain = volume;
            e->setControls(c);
            e->setPatch(press78::factoryPatch(jug));
            for (int note : {48, 52, 55, 60}) e->noteOn(note, 127);
            std::vector<float> l(48000), r(48000);
            e->process(l.data(), r.data(), l.size());
            return l;
        };
        const auto change = [](const std::vector<float>& a, const std::vector<float>& b) {
            double signal = 0.0, difference = 0.0;
            for (std::size_t i = 0; i < a.size(); ++i) { signal += a[i] * a[i]; difference += (a[i] - b[i]) * (a[i] - b[i]); }
            return 10.0 * std::log10(difference / signal);
        };
        const auto peak = [](const std::vector<float>& a) { double p = 0.0; for (float x : a) p = std::max(p, std::abs(double(x))); return p; };
        for (int supply : {1, 2}) REQUIRE(change(chord(0, 0.25), chord(supply, 0.25)) < -45.0);
        const auto ideal = chord(0, 2.0), batteries = chord(1, 2.0);
        REQUIRE(change(ideal, batteries) > -30.0 && peak(batteries) < peak(ideal));
    });
    test("a supply change fades without a step", [] {
        // A loud 50 Hz sine clips hard; the change lands on a positive peak.
        // Supplies 3 and 4 are fresh and spent batteries.
        const auto play = [](int from, int to) {
            press78::AmplifierCircuit a;
            a.prepare(48000.0);
            const auto set = [&a](int s) { a.setSupply(s > 2 ? 1 : s, s == 4 ? 1.0 : 0.0); };
            set(from); a.snapSupply();
            std::vector<double> out(14400);
            for (int i = 0; i < 14400; ++i) {
                if (i == 12720) set(to);
                double l = std::sin(tau * 50.0 * i / 48000.0), r = l;
                a.process(l, r, 1.0, 0.0, 1.0);
                out[i] = l;
            }
            return out;
        };
        double motion = 0.0;
        for (int supply : {0, 1, 2, 4}) {
            const auto steady = play(supply, supply);
            for (std::size_t i = 1; i < steady.size(); ++i) motion = std::max(motion, std::abs(steady[i] - steady[i - 1]));
        }
        for (const auto& [from, to] : std::vector<std::pair<int, int>>{{0, 1}, {1, 0}, {1, 2}, {2, 1}, {2, 0}, {3, 4}, {4, 3}, {4, 2}, {0, 4}}) {
            const auto switched = play(from, to);
            for (std::size_t i = 12700; i < switched.size(); ++i) REQUIRE(std::abs(switched[i] - switched[i - 1]) <= 1.5 * motion);
        }
    });
    test("spent cells follow the discharge curves", [] {
        // Idle rails at 0.2 A: fresh, 9.54 V behind 1.35 Ohm; the 50 %-of-life
        // row, 7.7493 V behind 2.214 Ohm, whose 6.7530 V at 0.45 A lies
        // 0.5274 of the way from fresh (8.9325 V) to spent (4.79995 V); spent,
        // 7.7767 V behind 6.615 Ohm.
        const std::vector<std::pair<double, double>> rails{{0.0, 9.54 - 0.27}, {2.1795 / 4.13255, 7.7493 - 0.4428}, {1.0, 7.7767 - 1.323}};
        for (const auto& [depletion, rail] : rails) {
            press78::AmplifierCircuit a;
            a.prepare(48000.0); a.setSupply(1, depletion); a.snapSupply();
            REQUIRE(std::abs(a.railVolts() - rail) < 1e-9);
        }
        double last = 1e9;
        for (int power = 100; power >= 1; --power) {
            press78::AmplifierCircuit a;
            a.prepare(48000.0); a.setSupply(1, (100 - power) / 99.0); a.snapSupply();
            REQUIRE(a.railVolts() < last && a.mixerLossAbove() == 0.0 && a.mixerLossBelow() == 0.0);
            last = a.railVolts();
        }
    });
    test("spent cells clip AUX sooner and sag it further", [] {
        // A sine at fresh cells' 1 % THD level.
        const double voltsPerUnit = std::pow(10.0, 44.5 / 20.0) / 11.0, amplitude = 0.891 * 3.56 / voltsPerUnit;
        double last = 0.0, lastMin = 1e9;
        for (double depletion : {0.0, 0.5, 1.0}) {
            double mean = 0.0, lowest = 0.0;
            const double d = distortion(1, amplitude, false, 1.0, &mean, &lowest, nullptr, depletion);
            REQUIRE(d > 2.0 * last && lowest < lastMin);
            last = d; lastMin = lowest;
        }
        REQUIRE(last > 0.10);
    });
    test("+5 V holds until the rail falls to 6.2 V, then follows it", [] {
        // The zener's 5.8 V knee plus 300 Ohm of 0.15 A / 111 base current.
        const double onset = 5.8 + 300.0 * 0.15 / 111.0;
        press78::FiveVoltSupply s;
        s.prepare(48000.0);
        for (double rail : {9.27, 7.0, 6.21, 6.1, 5.0, 4.0}) {
            s.settle(9.27);
            for (int i = 0; i < 48000; ++i) s.process(rail);
            const double drop = std::max(0.0, onset - rail);
            REQUIRE(std::abs(s.drop() - drop) < 1e-6 && std::abs(s.bias() - 0.5 * drop) < 1e-3);
        }
        // 50 ms after a fall to 5 V, +5 V has nearly followed, through the
        // 100 uF node, while the mixer bias's 110 ms leaves it far behind.
        s.settle(9.27);
        for (int i = 0; i < 2400; ++i) s.process(5.0);
        REQUIRE(s.drop() > 0.9 * (onset - 5.0) && s.bias() < 0.3 * 0.5 * (onset - 5.0));
    });
    test("spent cells distort loud chords at the default Volume", [] {
        unsigned jug = 0;
        while (std::string(press78::kFactoryVoices[jug].name) != "PSS 46 Jug") ++jug;
        const auto chord = [](int jack, int supply, int power, unsigned voice) {
            auto e = std::make_unique<press78::Press78Engine>();
            e->prepare(48000.0);
            press78::Controls c;
            c.outputJack = jack; c.chorusMode = 1; c.chorusMix = 1.0; c.outputCircuit = true; c.chipRate = 1;
            c.powerSupply = supply; c.power = power;
            e->setControls(c);
            e->setPatch(press78::factoryPatch(voice));
            for (int note : {48, 52, 55, 60}) e->noteOn(note, 127);
            std::vector<float> l(48000), r(48000);
            e->process(l.data(), r.data(), l.size());
            return l;
        };
        const auto change = [](const std::vector<float>& a, const std::vector<float>& b) {
            double signal = 0.0, difference = 0.0;
            for (std::size_t i = 0; i < a.size(); ++i) { signal += a[i] * a[i]; difference += (a[i] - b[i]) * (a[i] - b[i]); }
            return 10.0 * std::log10(difference / signal);
        };
        const auto fresh = chord(1, 1, 100, jug);
        const double most = change(fresh, chord(1, 1, 90, jug)), half = change(fresh, chord(1, 1, 50, jug)), spent = change(fresh, chord(1, 1, 1, jug));
        REQUIRE(most < -45.0 && most < half && half < spent && spent > -20.0);
        // Piano's chord stays inside fresh cells' swing; at 1 % most of its
        // change comes from +5 V narrowing the mixer (-31 dB without it).
        REQUIRE(change(chord(1, 1, 100, 0), chord(1, 1, 1, 0)) > -25.0);
        // The preamp draws no speaker current; the AC step is the adaptor.
        REQUIRE(chord(0, 1, 1, jug) == chord(0, 1, 100, jug));
        REQUIRE(chord(1, 1, 101, jug) == chord(1, 2, 100, jug));
    });
    test("controls sanitize the supply", [] {
        press78::Controls c;
        REQUIRE(c.powerSupply == 0);
        c.powerSupply = 7; REQUIRE(press78::sanitizeControls(c).powerSupply == 2);
        c.powerSupply = -3; REQUIRE(press78::sanitizeControls(c).powerSupply == 0);
        REQUIRE(c.power == 100);
        c.power = 0; REQUIRE(press78::sanitizeControls(c).power == 1);
        c.power = 200; REQUIRE(press78::sanitizeControls(c).power == 101);
    });
    test("the rail, +5 V and filter states return to rest after load on every supply", [] {
        for (const auto& [supply, depletion] : std::vector<std::pair<int, double>>{{1, 0.0}, {1, 1.0}, {2, 0.0}}) {
            press78::AmplifierCircuit loaded, fresh;
            loaded.prepare(48000.0); fresh.prepare(48000.0);
            loaded.setSupply(supply, depletion); loaded.snapSupply();
            fresh.setSupply(supply, depletion); fresh.snapSupply();
            const double idleRail = fresh.railVolts();
            for (int i = 0; i < 4800; ++i) {
                double l = 1.5 * std::sin(tau * 80.0 * i / 48000.0), r = -0.8 * l;
                loaded.process(l, r, 1.0, 0.0, 1.0);
            }
            REQUIRE(loaded.railVolts() < idleRail);
            if (depletion == 1.0) REQUIRE(loaded.mixerLossBelow() > 0.0);
            for (int i = 0; i < 48000 * 4; ++i) {
                double l = 0.0, r = 0.0;
                loaded.process(l, r, 1.0, 0.0, 1.0);
            }
            REQUIRE(loaded.railVolts() == idleRail);
            REQUIRE(loaded.mixerLossAbove() == 0.0 && loaded.mixerLossBelow() == 0.0);
            for (int i = 0; i < 512; ++i) {
                double l1 = 0.2 * std::sin(tau * 220.0 * i / 48000.0), r1 = l1;
                double l2 = l1, r2 = r1;
                loaded.process(l1, r1, 1.0, 0.0, 0.5);
                fresh.process(l2, r2, 1.0, 0.0, 0.5);
                REQUIRE(l1 == l2 && r1 == r2);
            }
        }
    });
    test("MatchedPolePair and OnePoleSectionPair match scalar DF-I and TDF-II lane-by-lane", [] {
        struct ScalarDf1 {
            double b0 = 1.0, b1 = 0.0, a1 = 0.0, x1 = 0.0, y1 = 0.0;
            double process(double x) noexcept {
                const double y = b0 * x + b1 * x1 - a1 * y1;
                x1 = x;
                y1 = y;
                return y;
            }
        };
        struct ScalarTdf2 {
            double b0 = 1.0, b1 = 0.0, a1 = 0.0, z1 = 0.0;
            double process(double x) noexcept {
                const double y = b0 * x + z1;
                z1 = b1 * x - a1 * y;
                return y;
            }
        };
        auto shelf = [](double ratio, double k) {
            return std::array<double, 3>{(ratio + k) / (1.0 + k), (ratio - k) / (1.0 + k), (1.0 - k) / (1.0 + k)};
        };
        const auto sL = shelf(0.55, 0.528);
        const auto sR = shelf(0.92, 0.8832);
        protocodus::dsp::filters::MatchedPolePair df1Pair;
        df1Pair.b0 = protocodus::dsp::math::Double2::Of(sL[0], sR[0]);
        df1Pair.b1 = protocodus::dsp::math::Double2::Of(sL[1], sR[1]);
        df1Pair.a1 = protocodus::dsp::math::Double2::Of(sL[2], sR[2]);
        ScalarDf1 df1L{sL[0], sL[1], sL[2]}, df1R{sR[0], sR[1], sR[2]};

        const std::array<double, 3> tL{0.84, 0.21, -0.35}, tR{0.62, -0.18, 0.44};
        protocodus::dsp::filters::OnePoleSectionPair tdf2Pair;
        tdf2Pair.SetCoefficients(protocodus::dsp::math::Double2::Of(tL[0], tR[0]),
                                 protocodus::dsp::math::Double2::Of(tL[1], tR[1]),
                                 protocodus::dsp::math::Double2::Of(tL[2], tR[2]));
        ScalarTdf2 tdf2L{tL[0], tL[1], tL[2]}, tdf2R{tR[0], tR[1], tR[2]};

        for (int i = 0; i < 256; ++i) {
            const double inL = (i == 0 ? 1.0 : 0.0) + 0.35 * std::sin(tau * 180.0 * i / 48000.0);
            const double inR = (i < 64 ? 0.5 : -0.25) + 0.4 * std::cos(tau * 1900.0 * i / 48000.0);
            const auto sOut = df1Pair.Process(protocodus::dsp::math::Double2::Of(inL, inR));
            const double refS0 = df1L.process(inL);
            const double refS1 = df1R.process(inR);
            REQUIRE(std::abs(sOut[0] - refS0) < 1e-13 && std::abs(sOut[1] - refS1) < 1e-13);

            const auto tOut = tdf2Pair.Process(sOut);
            const double refT0 = tdf2L.process(refS0);
            const double refT1 = tdf2R.process(refS1);
            REQUIRE(std::abs(tOut[0] - refT0) < 1e-13 && std::abs(tOut[1] - refT1) < 1e-13);
        }
        // Reset clears both lanes without stale carry-over.
        df1Pair.Reset();
        tdf2Pair.Reset();
        const auto zero = tdf2Pair.Process(df1Pair.Process(protocodus::dsp::math::Double2::Splat(0.0)));
        REQUIRE(zero[0] == 0.0 && zero[1] == 0.0);
    });
    test("stereo PolyADAA reduces swingShare aliasing on AUX and Phones", [] {
        constexpr std::size_t kN = 4096, kSettle = 1024;
        constexpr int kBin = 853; // ~9996 Hz at 48 kHz (off-grid)
        const double w = tau * static_cast<double>(kBin) / static_cast<double>(kN);
        for (double auxMix : {1.0, 0.0}) {
            const double phonesMix = 1.0 - auxMix;
            press78::AmplifierCircuit poly, ideal;
            poly.prepare(48000.0); ideal.prepare(48000.0);
            poly.setSupply(1, 0.5); poly.snapSupply();
            std::vector<double> polyL(kN), polyR(kN), rawL(kN), rawR(kN);
            const double voltsPerUnit = std::pow(10.0, 44.5 / 20.0) / 11.0;
            const double lim = auxMix > 0.0 ? 3.76 : 4.125;
            const double ampL = 2.2 * lim / voltsPerUnit;
            const double ampR = 1.8 * lim / voltsPerUnit;
            for (std::size_t i = 0; i < kSettle + kN; ++i) {
                double pl = ampL * std::sin(w * static_cast<double>(i));
                double pr = ampR * std::cos(w * static_cast<double>(i));
                double il = pl, ir = pr;
                poly.process(pl, pr, auxMix, phonesMix, 1.0);
                // Compare against un-antialiased ideal + memoryless swingShare at the same static limit.
                il *= press78::AmplifierCircuit::swingShare(il * voltsPerUnit, lim, lim);
                ir *= press78::AmplifierCircuit::swingShare(ir * voltsPerUnit, lim, lim);
                ideal.process(il, ir, auxMix, phonesMix, 1.0);
                if (i >= kSettle) {
                    polyL[i - kSettle] = pl; polyR[i - kSettle] = pr;
                    rawL[i - kSettle] = il; rawR[i - kSettle] = ir;
                }
            }
            auto aliasRatioDb = [&](const std::vector<double>& buf) {
                double fund = 0.0, alias = 0.0;
                for (int k = 1; k < static_cast<int>(kN / 2); ++k) {
                    double re = 0.0, im = 0.0;
                    const double wk = tau * static_cast<double>(k) / static_cast<double>(kN);
                    for (std::size_t n = 0; n < kN; ++n) {
                        const double win = 0.5 * (1.0 - std::cos(tau * static_cast<double>(n) / static_cast<double>(kN)));
                        re += buf[n] * win * std::cos(wk * static_cast<double>(n));
                        im -= buf[n] * win * std::sin(wk * static_cast<double>(n));
                    }
                    const double p = re * re + im * im;
                    bool isHarm = std::abs(k - kBin) <= 3;
                    for (int h = 2; !isHarm && h * kBin < static_cast<int>(kN / 2); ++h)
                        if (std::abs(k - h * kBin) <= 3) isHarm = true;
                    if (std::abs(k - kBin) <= 3) fund += p;
                    else if (!isHarm) alias += p;
                }
                return 10.0 * std::log10((alias + 1e-30) / (fund + 1e-30));
            };
            const double polyDbL = aliasRatioDb(polyL), rawDbL = aliasRatioDb(rawL);
            const double polyDbR = aliasRatioDb(polyR), rawDbR = aliasRatioDb(rawR);
            std::printf("  AmplifierCircuit jack=%s 10 kHz alias-to-fund: L=%.2f vs %.2f dB, R=%.2f vs %.2f dB\n",
                auxMix > 0.0 ? "AUX" : "Phones", polyDbL, rawDbL, polyDbR, rawDbR);
            // LinearPhaseFir5 restores 18 kHz (where 3*10 kHz folds) vs Bartlett's -3 dB droop,
            // while still reducing total 10 kHz aliasing by > 3 dB on both channels and jacks.
            REQUIRE(polyDbL < rawDbL - 3.0);
            REQUIRE(polyDbR < rawDbR - 3.0);
        }
    });
    test("AmplifierCircuit hot drive at 5 kHz & 10 kHz bounds peak and matches 16x brickwall fundamental", [] {
        constexpr int kOs = 16;
        constexpr int kHalf = 64;
        std::vector<double> kernel(2 * kHalf + 1);
        double kSum = 0.0;
        for (int i = -kHalf; i <= kHalf; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(kOs);
            const double sinc = (i == 0) ? 1.0 : std::sin(0.5 * tau * t) / (0.5 * tau * t);
            const double u = static_cast<double>(i + kHalf) / static_cast<double>(2 * kHalf);
            const double win = 0.35875 - 0.48829 * std::cos(tau * u)
                             + 0.14128 * std::cos(2.0 * tau * u) - 0.01168 * std::cos(3.0 * tau * u);
            kernel[static_cast<std::size_t>(i + kHalf)] = sinc * win;
            kSum += kernel[static_cast<std::size_t>(i + kHalf)];
        }
        for (double& v : kernel) v /= kSum;

        const double voltsPerUnit = std::pow(10.0, 44.5 / 20.0) / 11.0;
        const double idle = 9.54 - 1.35 * 0.2;
        for (double auxMix : {1.0, 0.0}) {
            const double phonesMix = 1.0 - auxMix;
            const double below = auxMix > 0.0 ? (3.66 + 0.376 * (idle - 9.0)) : (0.5 * idle - 0.51);
            const double railUnits = below / voltsPerUnit;
            auto clipFn = [&](double u) noexcept {
                return u * press78::AmplifierCircuit::swingShare(u * voltsPerUnit, below, below);
            };
            for (double freqHz : {5000.0, 10000.0}) {
                press78::AmplifierCircuit amp, linearRef;
                amp.prepare(48000.0); linearRef.prepare(48000.0);
                amp.setSupply(1, 0.0); amp.snapSupply();
                const double w = tau * freqHz / 48000.0;
                constexpr int kN = 4096, kS = 1024;
                double pk = 0.0, cY = 0.0, sY = 0.0, cI = 0.0, sI = 0.0;
                for (int n = 0; n < kN; ++n) {
                    double l = 0.5 * std::sin(w * n), r = l;
                    amp.process(l, r, auxMix, phonesMix, 1.0);
                    double yi = 0.0;
                    for (int k = -kHalf; k <= kHalf; ++k)
                        yi += kernel[static_cast<std::size_t>(k + kHalf)]
                            * clipFn(0.5 * std::sin(w * (n + static_cast<double>(k) / kOs)));
                    double ir = yi;
                    linearRef.process(yi, ir, auxMix, phonesMix, 1.0);
                    if (n >= kS) {
                        pk = std::max(pk, std::abs(l));
                        const double cs = std::cos(w * n), sn = std::sin(w * n);
                        cY += l * cs; sY += l * sn;
                        cI += yi * cs; sI += yi * sn;
                    }
                }
                const double fundDb = 20.0 * std::log10(std::hypot(cY, sY) / std::hypot(cI, sI));
                std::printf("  AmplifierCircuit %s hot drive f=%.0f Hz: peak=%.6f (<= %.6f), fund=%.3f dB\n",
                    auxMix > 0.0 ? "AUX" : "Phones", freqHz, pk, 1.25 * railUnits, fundDb);
                REQUIRE(pk <= 1.25 * railUnits);
                REQUIRE(std::abs(fundDb) <= 1.0);
            }
        }
    });
    test("AmplifierCircuit clipMix crossfade is phase-locked and recovers from NaN/Inf/1e20 and reset", [] {
        // Phase-lock across clipMix_ crossfade: 1 kHz probe during Ideal <-> Batteries transition.
        press78::AmplifierCircuit ideal, fade;
        ideal.prepare(48000.0); fade.prepare(48000.0);
        fade.setSupply(1, 0.0); fade.snapSupply();
        for (int i = 0; i < 480; ++i) {
            double l0 = 0.02 * std::sin(tau * 1000.0 * i / 48000.0), r0 = -l0;
            double l1 = l0, r1 = r0;
            if (i == 120) fade.setSupply(0); // fade Batteries -> Ideal over 5 ms (240 samples)
            ideal.process(l0, r0, 1.0, 0.0, 0.5);
            fade.process(l1, r1, 1.0, 0.0, 0.5);
            if (i >= 120 && i < 360) {
                REQUIRE(std::abs(l0 - l1) < 1e-4 && std::abs(r0 - r1) < 1e-4);
            }
        }
        // O(1) reset() bit-parity + NaN/Inf/1e20 recovery.
        press78::AmplifierCircuit dirty, fresh;
        dirty.prepare(48000.0); fresh.prepare(48000.0);
        dirty.setSupply(1, 0.8); dirty.snapSupply();
        fresh.setSupply(1, 0.8); fresh.snapSupply();
        for (int i = 0; i < 256; ++i) {
            double l = (i == 10) ? std::numeric_limits<double>::quiet_NaN()
                     : (i == 11) ? std::numeric_limits<double>::infinity()
                     : (i == 12) ? -std::numeric_limits<double>::infinity()
                     : (i == 13) ? 1.0e20
                     : 0.5 * std::sin(tau * 440.0 * i / 48000.0);
            double r = (i == 14) ? std::numeric_limits<double>::quiet_NaN() : -0.7 * l;
            dirty.process(l, r, 1.0, 0.0, 1.0);
            REQUIRE(std::isfinite(l) && std::isfinite(r));
        }
        // Clean audio after non-finite spikes stays finite and non-zero.
        double cleanRms = 0.0;
        for (int i = 0; i < 256; ++i) {
            double l = 0.1 * std::sin(tau * 440.0 * i / 48000.0), r = l;
            dirty.process(l, r, 1.0, 0.0, 0.5);
            REQUIRE(std::isfinite(l) && std::isfinite(r));
            cleanRms += l * l;
        }
        REQUIRE(cleanRms > 1e-3);
        dirty.reset();
        for (int i = 0; i < 256; ++i) {
            double l1 = 0.4 * std::sin(tau * 330.0 * i / 48000.0), r1 = -0.5 * l1;
            double l2 = l1, r2 = r1;
            dirty.process(l1, r1, 1.0, 0.0, 0.8);
            fresh.process(l2, r2, 1.0, 0.0, 0.8);
            REQUIRE(l1 == l2 && r1 == r2);
        }
    });
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
