#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>

// Compares two patches at the same loudness, so the louder one doesn't win by default.
//
// An effect is only as loud as what goes in, and the two versions are never heard over
// the same bar of music. So when both had input, what is compared is output over input.
struct Loudness
{
    float in    = 0.0f;   // mean square, recent seconds weighted most
    float out   = 0.0f;
    float heard = 0.0f;   // seconds of sound behind the two numbers

    static constexpr float kEnough = 0.4f;    // seconds before the numbers mean anything
    static constexpr float kSilent = 1.0e-6f; // -60 dBFS
    static constexpr float kFloor  = 0.1f;    // never turn a version down by more than 20 dB

    // The gain that brings `mine` down to `other`. Never above 1: this runs after the
    // output guard, so it may only make things quieter.
    static float gainToMatch(const Loudness& mine, const Loudness& other)
    {
        if (mine.heard < kEnough || other.heard < kEnough)
            return 1.0f;
        const bool bothHadInput = mine.in > kSilent && other.in > kSilent;
        const float a = bothHadInput ? mine.out / mine.in : mine.out;
        const float b = bothHadInput ? other.out / other.in : other.out;
        return a > b ? std::max(kFloor, std::sqrt(b / a)) : 1.0f;
    }
};

// add() runs on the audio thread, read() anywhere. reset() may run only while no audio
// block is in flight. The three numbers can come from neighbouring blocks, which an
// average doesn't notice.
class LoudnessMeter
{
public:
    void add(float inMeanSquare, float outMeanSquare, float seconds)
    {
        if (! (outMeanSquare > Loudness::kSilent))
            return;                              // a pause is not a quiet patch
        const float keep = std::exp(-seconds / kWindow);
        const auto blend = [keep, first = weight == 0.0f](std::atomic<float>& mean, float x)
        {
            const float old = mean.load(std::memory_order_relaxed);
            mean.store(first ? x : x + (old - x) * keep, std::memory_order_relaxed);
        };
        blend(in,  inMeanSquare);
        blend(out, outMeanSquare);
        weight += seconds;
        heard.store(weight, std::memory_order_relaxed);
    }

    Loudness read() const
    {
        return { in.load(std::memory_order_relaxed), out.load(std::memory_order_relaxed),
                 heard.load(std::memory_order_relaxed) };
    }

    void reset()
    {
        weight = 0.0f;
        for (auto* v : { &in, &out, &heard })
            v->store(0.0f, std::memory_order_relaxed);
    }

private:
    static constexpr float kWindow = 3.0f;   // seconds
    float weight = 0.0f;                     // audio thread, and reset()
    std::atomic<float> in { 0.0f }, out { 0.0f }, heard { 0.0f };
};
