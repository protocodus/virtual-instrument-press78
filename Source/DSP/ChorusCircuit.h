#pragma once
#include "ProtocodusDSP/Filters/AnalogFilter.h"
#include "ProtocodusDSP/Math/Builtins.h"
#include "ProtocodusDSP/Math/Complex.h"

#include <array>

namespace press78 {
// The BBD chorus's analog wet path, from the Yamaha PSS-270 schematic
// (drawing KEC-11463, read 2026-10-20) and verified against the PSS-780
// XE422 AM board silkscreen (4558DV NJM4558 dual op-amp, MN3206 IC2 / MN3102
// IC3 BBD pair, 390K/68P/2.7K clock parts, 22K Sallen-Key filter resistors,
// and 47K/220P/1000P active mixer and right-channel inverter parts; see
// Docs/research/target-am-board-2026-10-19.md). The recorded effective chorus
// keeps its delay law, LFO and gains; this adds the wet signal's band limits
// and the right channel's inverter pole on top of it.
//
// Pre-BBD: 0.1 uF series, 1.5 kOhm, then 33 nF to ground at the BBD input,
// which is biased by 100k/100k from +5 V (50 kOhm to AC ground):
//   s C1 Rb / (1 + s (C1 R1 + C2 Rb + C1 Rb) + s^2 C1 R1 C2 Rb)
// Poles at 23.5 Hz and 4.35 kHz, with the 0.1u/33n divider's -2.7 dB.
// Post-BBD: 0.1 uF coupling into 100k/100k bias (50 kOhm), then a
// unity-gain Sallen-Key, 22k + 22k, 12 nF feedback, 680 pF to ground
// (f0 2.53 kHz, Q 2.1), with the wet JFET switch taken as fully on:
//   s C0 Rb / (B (1 + s C0 Rb) + s Rb C2 + s^2 Rb R2 C1 C2),
//   B = 1 + s C2 (R1 + R2) + s^2 R1 R2 C1 C2
// Pre and post together: -1.6 dB at 100 Hz, +4.1 dB at 2.39 kHz, -8.2 dB at
// 4 kHz and -19 dB at 6 kHz, relative to 1 kHz.
// Inverter: 47k in, 47k with 220 pF feedback, a pole at 15.4 kHz on the
// anti-phase (right) wet signal only.
//
// Two conventions, not circuit values: the pair is normalised to unity at
// 1 kHz, where the recorded fit's wet gain was identified, and its 1 kHz
// group delay (0.092 ms) comes off the recorded delay so the fitted timing
// still holds there. The pre-BBD stage runs after the delay read: at the
// recorded depth the delay moves by under 4 us per ms (at most a 0.4 %
// pitch shift), so swapping the two linear stages is inaudible.
class ChorusCircuit {
public:
    void prepare(double sampleRate) noexcept {
        constexpr double c1 = 0.1e-6, r1 = 1.5e3, c2 = 33e-9, rb = 50e3;
        constexpr double c0 = 0.1e-6, rp = 50e3, ra = 22e3, rbk = 22e3, cf = 12e-9, cg = 680e-12;
        constexpr double ri = 47e3, ci = 220e-12;
        const std::array<double, 3> preB{0.0, c1 * rb, 0.0};
        const std::array<double, 3> preA{1.0, c1 * r1 + c2 * rb + c1 * rb, c1 * r1 * c2 * rb};
        const double t = c0 * rp, b1 = cg * (ra + rbk), b2 = ra * rbk * cf * cg;
        const std::array<double, 4> postA{1.0, b1 + t + rp * cg, b2 + b1 * t + rp * rbk * cf * cg, b2 * t};
        const double gain = protocodus::dsp::math::Abs(response(preB, preA, t, postA, 1000.0));
        pre_.Design(preB, preA, sampleRate, 4350.0);
        post_.Design({0.0, t / gain, 0.0, 0.0}, postA, sampleRate, 2532.5);
        inverter_.Design({1.0, 0.0}, {1.0, ri * ci}, sampleRate, 15392.0);
        // Group delay at 1 kHz from the phase slope of the analog pair.
        const double dw = protocodus::dsp::math::kTwoPi;
        delaySeconds_ = -protocodus::dsp::math::Arg(response(preB, preA, t, postA, 1001.0) / response(preB, preA, t, postA, 999.0)) / (2.0 * dw);
    }
    void reset() noexcept { pre_.Reset(); post_.Reset(); inverter_.Reset(); silent_ = true; }
    double delaySeconds() const noexcept { return delaySeconds_; }
    // Returns the in-phase wet signal. antiPhase receives it through the
    // inverter's pole; the caller applies the inversion's sign.
    double process(double bbdOutput, double& antiPhase) noexcept {
        if (silent_) {
            if (bbdOutput == 0.0) { antiPhase = 0.0; return 0.0; }
            silent_ = false;
        } else if (bbdOutput == 0.0 && pre_.Settled() && post_.Settled() && inverter_.Settled()) {
            reset();
            antiPhase = 0.0;
            return 0.0;
        }
        const double wet = post_.Process(pre_.Process(bbdOutput));
        antiPhase = inverter_.Process(wet);
        return wet;
    }

private:
    static protocodus::dsp::math::Complex response(const std::array<double, 3>& preB, const std::array<double, 3>& preA,
                                                   double postB, const std::array<double, 4>& postA, double hz) noexcept {
        const protocodus::dsp::math::Complex s(0.0, protocodus::dsp::math::kTwoPi * hz);
        return (preB[1] * s) / (preA[0] + preA[1] * s + preA[2] * s * s)
             * (postB * s) / (postA[0] + postA[1] * s + postA[2] * s * s + postA[3] * s * s * s);
    }
    protocodus::dsp::filters::AnalogFilter<2> pre_{};
    protocodus::dsp::filters::AnalogFilter<3> post_{};
    protocodus::dsp::filters::AnalogFilter<1> inverter_{};
    double delaySeconds_ = 0.0;
    bool silent_ = true;
};
} // namespace press78
