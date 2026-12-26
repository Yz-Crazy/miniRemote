#pragma once

#include "media/AudioFrames.h"

#include <windows.h>

#include <functional>

namespace remote {

struct LoopbackResult {
    HRESULT code;
    const char *operation;
    int discontinuities = 0;
};

LoopbackResult captureLoopback(const std::function<bool()> &keepRunning,
                               const std::function<void(const AudioFrames::Block &, bool)> &consume);

LoopbackResult playAudio(const std::function<bool()> &keepRunning,
                         const std::function<bool(AudioFrames::Block &)> &nextBlock);

}
