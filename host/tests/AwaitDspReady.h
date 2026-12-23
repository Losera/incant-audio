#pragma once
// Call after onFaustCompileSuccess and before rendering.
//
// The success callback fires just BEFORE the engine marks the patch ready
// (FaustEngine::runCompile, steps 5-6), and until then processBlock passes its
// input through. A test that renders straight away can therefore measure one
// block that never reached the DSP. That failed CI three times on correct code
// (PF-091).
#include "../Source/PluginProcessor.h"

#include <chrono>
#include <thread>

inline bool awaitDspReady(PluginForgeProcessor& p, int timeoutMs)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (! p.isDspReadyForTest())
    {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}
