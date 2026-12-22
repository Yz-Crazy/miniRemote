#include "WasapiLoopback.h"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <QScopeGuard>

#include <cstring>

namespace remote {
namespace {

using Microsoft::WRL::ComPtr;

template<typename Operation>
LoopbackResult withPlaybackDevice(DWORD streamFlags, Operation &&operation)
{
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(result))
        return {result, "CoInitializeEx"};
    const auto uninitialize = qScopeGuard([] { CoUninitialize(); });

    ComPtr<IMMDeviceEnumerator> devices;
    result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(devices.GetAddressOf()));
    if (FAILED(result))
        return {result, "CoCreateInstance"};
    ComPtr<IMMDevice> device;
    result = devices->GetDefaultAudioEndpoint(eRender, eMultimedia, &device);
    if (FAILED(result))
        return {result, "GetDefaultAudioEndpoint"};
    ComPtr<IAudioClient> client;
    result = device->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr,
                              reinterpret_cast<void **>(client.GetAddressOf()));
    if (FAILED(result))
        return {result, "Activate"};

    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = AudioFrames::channels;
    format.nSamplesPerSec = AudioFrames::sampleRate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = format.nChannels * sizeof(std::int16_t);
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
    constexpr DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    result = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags | streamFlags, 400000, 0, &format, nullptr);
    if (FAILED(result))
        return {result, "Initialize"};
    return operation(client.Get());
}

LoopbackResult capturePackets(IAudioClient *client, const std::function<bool()> &keepRunning,
                              const std::function<void(const AudioFrames::Block &, bool)> &consume)
{
    ComPtr<IAudioCaptureClient> capture;
    HRESULT result = client->GetService(IID_PPV_ARGS(capture.GetAddressOf()));
    if (FAILED(result))
        return {result, "GetService"};
    result = client->Start();
    if (FAILED(result))
        return {result, "Start"};
    auto stop = qScopeGuard([&] { client->Stop(); });

    AudioFrames blocks;
    int discontinuities = 0;
    bool pendingGap = false;
    while (keepRunning()) {
        BYTE *data = nullptr;
        UINT32 frames = 0;
        DWORD packetFlags = 0;
        result = capture->GetBuffer(&data, &frames, &packetFlags, nullptr, nullptr);
        if (result == AUDCLNT_S_BUFFER_EMPTY) {
            Sleep(5);
            continue;
        }
        if (FAILED(result))
            return {result, "GetBuffer", discontinuities};
        auto release = qScopeGuard([&] { capture->ReleaseBuffer(frames); });
        const bool silent = (packetFlags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
        const bool gap = (packetFlags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0;
        if (gap) {
            ++discontinuities;
            pendingGap = true;
        }
        std::span<const std::int16_t> samples;
        if (data && !silent)
            samples = {reinterpret_cast<const std::int16_t *>(data), size_t(frames) * AudioFrames::channels};
        if (!blocks.append(samples, frames, silent, gap, [&](const AudioFrames::Block &block) {
            consume(block, pendingGap);
            pendingGap = false;
        }))
            return {E_UNEXPECTED, "packet", discontinuities};
        release.dismiss();
        result = capture->ReleaseBuffer(frames);
        if (FAILED(result))
            return {result, "ReleaseBuffer", discontinuities};
    }
    stop.dismiss();
    return {client->Stop(), "Stop", discontinuities};
}

LoopbackResult renderBlocks(IAudioClient *client, const std::function<bool()> &keepRunning,
                            const std::function<bool(AudioFrames::Block &)> &nextBlock)
{
    ComPtr<IAudioRenderClient> render;
    HRESULT result = client->GetService(IID_PPV_ARGS(render.GetAddressOf()));
    if (FAILED(result))
        return {result, "GetService"};
    UINT32 capacity = 0;
    result = client->GetBufferSize(&capacity);
    if (FAILED(result))
        return {result, "GetBufferSize"};
    constexpr UINT32 count = AudioFrames::framesPerBlock;
    if (capacity < count)
        return {AUDCLNT_E_BUFFER_TOO_LARGE, "GetBufferSize"};

    bool started = false;
    bool draining = false;
    auto stop = qScopeGuard([&] {
        if (started)
            client->Stop();
    });
    AudioFrames::Block block{};
    while (keepRunning()) {
        UINT32 padding = 0;
        result = client->GetCurrentPadding(&padding);
        if (FAILED(result))
            return {result, "GetCurrentPadding"};
        if (draining && !padding)
            break;
        if (draining || padding > std::min(capacity, 2 * count) - count) {
            Sleep(2);
            continue;
        }
        if (!nextBlock(block)) {
            draining = true;
            continue;
        }
        BYTE *data = nullptr;
        result = render->GetBuffer(count, &data);
        if (FAILED(result))
            return {result, "GetBuffer"};
        std::memcpy(data, block.data(), block.size() * sizeof(block.front()));
        result = render->ReleaseBuffer(count, 0);
        if (FAILED(result))
            return {result, "ReleaseBuffer"};
        if (!started) {
            result = client->Start();
            if (FAILED(result))
                return {result, "Start"};
            started = true;
        }
    }
    stop.dismiss();
    return {started ? client->Stop() : S_FALSE, "Stop"};
}

}

LoopbackResult captureLoopback(const std::function<bool()> &keepRunning,
                               const std::function<void(const AudioFrames::Block &, bool)> &consume)
{
    if (!keepRunning || !consume)
        return {E_INVALIDARG, "callbacks"};
    return withPlaybackDevice(AUDCLNT_STREAMFLAGS_LOOPBACK, [&](IAudioClient *client) {
        return capturePackets(client, keepRunning, consume);
    });
}

LoopbackResult playAudio(const std::function<bool()> &keepRunning,
                         const std::function<bool(AudioFrames::Block &)> &nextBlock)
{
    if (!keepRunning || !nextBlock)
        return {E_INVALIDARG, "callbacks"};
    return withPlaybackDevice(0, [&](IAudioClient *client) {
        return renderBlocks(client, keepRunning, nextBlock);
    });
}

}
