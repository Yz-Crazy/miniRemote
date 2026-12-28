#include "WindowsH264.h"
#include "HevcVideo.h"
#include "media/HevcProbeFrame.h"
#include "DxvaVideo.h"
#include "media/HardwareVideo.h"
#ifdef MINIREMOTE_HAS_AMF
#include "AmdVideo.h"
#endif
#ifdef MINIREMOTE_HAS_VPL
#include "IntelVideo.h"
#endif

namespace remote {
namespace {

struct Sender {
    const RemoteH264 &api;
    void *encoder;
    ~Sender() { api.closeEncoder(encoder); }
};

struct Receiver {
    const RemoteH264 &api;
    void *decoder;
    ~Receiver() { api.closeDecoder(decoder); }
};

} // namespace

void *openNvenc(const VideoAdapter &, int, int, int, uint32_t);

void *openWindowsEncoder(std::span<const VideoAdapter> adapters, int w, int h, int fps, uint32_t rate, bool hevc)
{
    for (const auto &adapter : adapters) {
#ifdef MINIREMOTE_HAS_AMF
        if (adapter.desc.VendorId == 0x1002) {
            if (auto *p = (hevc ? openAmdHevcEncoder : openAmdEncoder)(adapter, w, h, fps, rate))
                return new Sender{amdVideo(), p};
        }
#endif
#ifdef MINIREMOTE_HAS_VPL
        if (adapter.desc.VendorId == 0x8086) {
            if (auto *p = (hevc ? openIntelHevcEncoder : openIntelEncoder)(adapter, w, h, fps, rate))
                return new Sender{intelVideo(), p};
        }
#endif
        if (adapter.desc.VendorId == 0x10de) {
            if (auto *p = (hevc ? openNvencHevc : openNvenc)(adapter, w, h, fps, rate))
                return new Sender{hevc ? nvidiaHevc() : hardwareVideo(), p};
        }
    }
    return nullptr;
}

template<bool Hevc>
static const RemoteH264 &senderApi()
{
    static const RemoteH264 api{
        [](int w, int h, int fps, uint32_t rate) -> void * {
            return openWindowsEncoder(videoAdapters(), w, h, fps, rate, Hevc);
        },
        [](void *p) { delete static_cast<Sender *>(p); },
        [](void *p, int fps, uint32_t rate, bool key, void *context, FillNv12 fill, WriteH264 write) {
            auto *sender = static_cast<Sender *>(p);
            return sender && sender->api.encode(sender->encoder, fps, rate, key, context, fill, write);
        },
        nullptr, nullptr, nullptr,
        [](void *texture, int w, int h, int fps, uint32_t rate) -> void * {
            const auto &nv = Hevc ? nvidiaHevc() : hardwareVideo();
            auto *p = nv.openTextureEncoder(texture, w, h, fps, rate);
            return p ? new Sender{nv, p} : nullptr;
        },
        [](void *p, void *texture, int fps, uint32_t rate, bool key, void *context, WriteH264 write) {
            auto *sender = static_cast<Sender *>(p);
            return sender && sender->api.encodeTexture &&
                   sender->api.encodeTexture(sender->encoder, texture, fps, rate, key, context, write);
        }};
    return api;
}

const RemoteH264 &windowsH264Sender(bool hevc)
{
    return hevc ? senderApi<true>() : senderApi<false>();
}

void *openNvdec(const VideoAdapter &adapter, int *avcTiers);

void *openWindowsDecoder(std::span<const VideoAdapter> adapters, bool hevc, DecoderMode mode, int *nvdecAvcTiers)
{
    for (const auto &adapter : adapters) {
        if (mode != DecoderMode::Dxva && adapter.desc.VendorId == 0x10de) {
            if (auto *decoder = hevc ? openNvdecHevc(adapter) : openNvdec(adapter, nvdecAvcTiers)) {
                const auto &api = hevc ? nvidiaHevc() : hardwareVideo();
                if (!hevc)
                    return new Receiver{api, decoder};
                RemoteSurface sample{};
                const bool ok = api.decode(decoder, HevcRedIdr, sizeof(HevcRedIdr), &sample) &&
                                sample.handle && sample.texture && sample.width == 320 && sample.height == 180;
                if (sample.handle)
                    sample.release(sample.handle);
                api.closeDecoder(decoder);
                // Reopen so that no reference pictures survive the probe.
                if (ok) {
                    if (auto *clean = openNvdecHevc(adapter))
                        return new Receiver{api, clean};
                }
            }
        }
#ifdef MINIREMOTE_HAS_VPL
        if (mode != DecoderMode::Dxva && adapter.desc.VendorId == 0x8086) {
            if (auto *decoder = (hevc ? openIntelHevcDecoder : openIntelDecoder)(adapter))
                return new Receiver{intelVideo(), decoder};
        }
#endif
#ifdef MINIREMOTE_HAS_AMF
        if (mode != DecoderMode::Dxva && adapter.desc.VendorId == 0x1002) {
            if (auto *decoder = (hevc ? openAmdHevcDecoder : openAmdDecoder)(adapter))
                return new Receiver{amdVideo(), decoder};
        }
#endif
        if (mode == DecoderMode::Vendor)
            continue;
        if (auto *decoder = hevc ? openDxvaHevcDecoder(adapter) : openDxvaDecoder(adapter, true))
            return new Receiver{dxvaVideo(), decoder};
    }
    return nullptr;
}

template<bool Hevc>
static const RemoteH264 &receiverApi()
{
    static const RemoteH264 api{
        nullptr, nullptr, nullptr,
        []() -> void * {
            return openWindowsDecoder(videoAdapters(), Hevc);
        },
        [](void *p) { delete static_cast<Receiver *>(p); },
        [](void *p, const uint8_t *data, size_t size, RemoteSurface *out) {
            const auto *receiver = static_cast<Receiver *>(p);
            return receiver && receiver->api.decode(receiver->decoder, data, size, out);
        }};
    return api;
}

const RemoteH264 &windowsH264Receiver(bool hevc)
{
    return hevc ? receiverApi<true>() : receiverApi<false>();
}

} // namespace remote
