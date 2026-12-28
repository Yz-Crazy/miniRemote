#pragma once

#include "api/VideoQuality.h"
#include "VideoCodec.h"

#include <algorithm>
#include <cstdint>
#include <span>
#include <tuple>
#include <vector>

namespace remote {

// One entry per tested bitstream configuration. The adapter number is a local
// preference rank, never a DXGI index or a persistent hardware identifier.
enum class VideoBackend { Nvenc, Nvdec, Amf, Qsv, OneVpl, Dxva, OpenH264, FFmpeg };
enum class StreamProfile { HevcMain, AvcHigh, AvcConstrainedBaseline };

struct VideoOption {
    VideoBackend backend;
    int adapter;
    StreamProfile profile;
    int level;
    unsigned tiers;

    bool software() const { return backend == VideoBackend::OpenH264 || backend == VideoBackend::FFmpeg; }

    bool acceptsTier(int tier) const
    {
        if (tier < 0 || tier > V3LastTier)
            return false;
        const auto &quality = VideoQualities[tier];
        if (backend == VideoBackend::OpenH264 && quality.fps > 60)
            return false;
        if (backend == VideoBackend::FFmpeg) {
            // FFmpeg follows the sender's cadence for each supported AVC size.
            for (int i = 0; i <= GameTier; ++i) {
                if ((tiers & (1u << i)) && VideoQualities[i].limit == quality.limit)
                    return true;
            }
            return false;
        }
        return tiers & (1u << tier);
    }

    bool valid(bool sending) const
    {
        if (level <= 0 || !(tiers & 1u) || tiers >> (V3LastTier + 1))
            return false;
        if (profile != StreamProfile::HevcMain && profile != StreamProfile::AvcHigh &&
            profile != StreamProfile::AvcConstrainedBaseline)
            return false;
        if (profile == StreamProfile::HevcMain) {
            for (int i = GameTier; i <= V3LastTier; ++i) {
                const auto &q = VideoQualities[i];
                const auto samples = q.limit.width * q.limit.height * q.fps;
                if ((tiers & (1u << i)) && level < (samples > 267'386'880 ? 153 : 150))
                    return false;
            }
        } else if (tiers >> (GameTier + 1)) {
            return false;
        }
        if (software())
            return adapter == -1 && profile != StreamProfile::HevcMain &&
                   backend == (sending ? VideoBackend::OpenH264 : VideoBackend::FFmpeg);
        if (adapter < 0)
            return false;
        if (sending)
            return backend == VideoBackend::Nvenc || backend == VideoBackend::Amf || backend == VideoBackend::Qsv;
        return backend == VideoBackend::Nvdec || backend == VideoBackend::Amf ||
               backend == VideoBackend::OneVpl || backend == VideoBackend::Dxva;
    }

    bool operator==(const VideoOption &) const = default;
};

struct VideoRoute {
    VideoOption encoder;
    VideoOption decoder;
    int tier;

    bool operator==(const VideoRoute &) const = default;
};

inline auto adapterPriority(int sender, int receiver, bool hevc)
{
    return std::tuple{std::int64_t(sender) + receiver, sender, !hevc};
}

inline VideoCodec selectNativeCodec(const VideoOffer &encoders, const VideoOffer &decoders)
{
    if (encoders.qualityV5 != decoders.qualityV5 || encoders.qualityV4 != decoders.qualityV4 ||
        (decoders.softwareTiers & ~FFmpegSizes) || !encoders.valid() || !decoders.valid())
        return VideoCodec::None;
    if (encoders.hevc >= 0 && decoders.hevc >= 0 &&
        (encoders.avc < 0 || decoders.avc < 0 ||
         adapterPriority(encoders.hevc, decoders.hevc, true) < adapterPriority(encoders.avc, decoders.avc, false))) {
        const int tiers = encoders.hevcTiers & decoders.hevcTiers;
        if (tiers & (1 << Uhd144Tier))
            return VideoCodec::H265Main61;
        if (tiers & ((1 << Uhd90Tier) | (1 << Uhd120Tier)))
            return VideoCodec::H265Main52;
        return tiers ? VideoCodec::H265Main51 : VideoCodec::H265Main41;
    }
    const auto selected = selectVideoCodec(encoders.codecs(), decoders.codecs());
    if (selected == VideoCodec::H264High51 && (encoders.avcTiers & decoders.avcTiers & Avc52Tiers))
        return VideoCodec::H264High52;
    return selected;
}

// Only v5 software routes carry explicit base tiers. Hardware offers keep
// the original three implicit tiers and their independently probed extensions.
inline int softwareRouteTiers(VideoCodec codec, const VideoOffer &encoders, const VideoOffer &decoders)
{
    if (!softwareH264(codec) || !encoders.qualityV5 || !decoders.qualityV5)
        return 1;
    const auto hardware = [](const VideoOffer &offer) {
        return BaseTiers | (offer.game ? offer.avcTiers | (1 << GameTier) : offer.avcTiers & (1 << Saver60Tier));
    };
    const int sent = softwareEncoder(codec) ? encoders.softwareTiers : hardware(encoders);
    if (!softwareDecoder(codec))
        return sent & hardware(decoders);
    int accepted = 0;
    for (int size = 0; size <= LastTier; ++size) {
        if (!(decoders.softwareTiers & (1 << size)))
            continue;
        for (int tier = 0; tier <= LastTier; ++tier) {
            if (VideoQualities[tier].limit == VideoQualities[size].limit)
                accepted |= 1 << tier;
        }
    }
    return sent & accepted;
}

inline int softwareRouteLevel(VideoCodec codec, const VideoOffer &encoders, const VideoOffer &decoders)
{
    if (!softwareH264(codec) || !encoders.qualityV5 || !decoders.qualityV5)
        return 0;
    const int tiers = softwareRouteTiers(codec, encoders, decoders);
    if (tiers & Avc52Tiers)
        return 52;
    return tiers & ~(BaseTiers | (1 << Saver60Tier)) ? 51 : 42;
}

inline int commonExtraTiers(VideoCodec codec, const VideoOffer &local, const VideoOffer &remote)
{
    if (isHevc(codec) && codec != VideoCodec::H265Main41)
        return local.hevcTiers & remote.hevcTiers;
    const int avc = local.avcTiers & remote.avcTiers;
    if (highRateAvc(codec))
        return (avc & (codec == VideoCodec::H264High52 ? AvcExtraTiers : AvcExtraTiers & ~Avc52Tiers)) | (1 << GameTier);
    return codec == VideoCodec::H264Hardware ? avc & (1 << Saver60Tier) : 0;
}

// This legacy ceiling search relies on the ordered v3 prefix only.
// Fixed 8-bit SDR, HEVC Main tier or AVC packetization mode 1. Encoders
// specify their output level, decoders specify the maximum accepted level.
inline std::vector<VideoRoute> videoRoutes(std::span<const VideoOption> encoders,
                                           std::span<const VideoOption> decoders,
                                           int ceiling, bool requestGame = false)
{
    std::vector<VideoRoute> routes;
    if (ceiling < 0 || ceiling > V3LastTier)
        return routes;
    for (const auto &encoder : encoders) {
        if (!encoder.valid(true))
            continue;
        for (const auto &decoder : decoders) {
            if (!decoder.valid(false) || encoder.profile != decoder.profile || encoder.level > decoder.level)
                continue;
            int tier = ceiling;
            while (!encoder.acceptsTier(tier) || !decoder.acceptsTier(tier))
                --tier; // Both endpoints must include the weak-network tier.
            routes.push_back({encoder, decoder, tier});
        }
    }
    const auto rank = [requestGame](const VideoRoute &route) {
        const auto &[encoder, decoder, tier] = route;
        const int mode = 2 * int(encoder.software()) + int(decoder.software());
        return std::tuple{mode, requestGame && tier != GameTier,
                          adapterPriority(encoder.adapter, decoder.adapter, encoder.profile == StreamProfile::HevcMain),
                          -tier, decoder.backend == VideoBackend::Dxva,
                          encoder.profile, encoder.level, decoder.level, encoder.backend, decoder.backend,
                          encoder.tiers, decoder.tiers};
    };
    std::sort(routes.begin(), routes.end(), [&](const auto &a, const auto &b) { return rank(a) < rank(b); });
    routes.erase(std::unique(routes.begin(), routes.end()), routes.end());
    return routes;
}

} // namespace remote
