#pragma once

#include <CoreVideo/CVPixelBuffer.h>
#include <memory>

namespace remote {

// Confined to one render thread. The caller samples the borrowed RGBA
// texture on the same MTLCommandQueue before submitting the next frame.
class MetalVideo {
public:
    explicit MetalVideo(void *commandQueue);
    ~MetalVideo();
    void *convert(CVPixelBufferRef pixel, int width, int height);

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
