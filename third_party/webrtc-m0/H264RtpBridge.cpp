#include "H264RtpBridge.h"

#include "common_video/h264/h264_common.h"
#include "modules/rtp_rtcp/source/rtp_format_h264.h"
#include "modules/rtp_rtcp/source/rtp_packet.h"
#include "modules/rtp_rtcp/source/rtp_packet_to_send.h"
#include "modules/rtp_rtcp/source/video_rtp_depacketizer_h264.h"
#include "modules/video_coding/codecs/h264/include/h264_globals.h"
#include "modules/video_coding/h264_sps_pps_tracker.h"

#include <algorithm>
#include <vector>

namespace {

namespace H264 = webrtc::H264;
using Tracker = webrtc::video_coding::H264SpsPpsTracker;

constexpr size_t maxAccessUnitBytes = 2 * 1024 * 1024;
constexpr uint32_t maxPayloadBytes = 1200;
constexpr uint32_t ticksPerFrame = 90000 / 120;
constexpr uint32_t ssrc = 0x4d305254;
constexpr uint8_t payloadType = 96;

struct Loopback {
    MiniRemoteM0RtpStats &stats;
    webrtc::VideoRtpDepacketizerH264 depacketizer;
    Tracker tracker;
    uint16_t sequence = 0;

    const char *transfer(const uint8_t *data, size_t length,
                         MiniRemoteM0WriteFrame writeFrame, void *context)
    {
        if (length > maxAccessUnitBytes)
            return "access_unit_too_large";
        webrtc::RtpPacketizer::PayloadSizeLimits limits;
        limits.max_payload_len = maxPayloadBytes;
        webrtc::RtpPacketizerH264 packetizer({data, length}, limits,
                                             webrtc::H264PacketizationMode::NonInterleaved);
        if (packetizer.NumPackets() == 0)
            return "packetize";

        const uint32_t timestamp = stats.frames * ticksPerFrame;
        std::vector<uint8_t> frame;
        while (packetizer.NumPackets() > 0) {
            webrtc::RtpPacketToSend outgoing(nullptr);
            outgoing.SetPayloadType(payloadType);
            outgoing.SetSsrc(ssrc);
            outgoing.SetSequenceNumber(sequence);
            outgoing.SetTimestamp(timestamp);
            if (!packetizer.NextPacket(&outgoing))
                return "packetize";

            webrtc::RtpPacket incoming;
            if (!incoming.Parse(outgoing.data(), outgoing.size()) || incoming.payload_size() == 0
                || incoming.payload_size() > maxPayloadBytes || incoming.Ssrc() != ssrc
                || incoming.PayloadType() != payloadType || incoming.SequenceNumber() != sequence
                || incoming.Timestamp() != timestamp || incoming.Marker() != (packetizer.NumPackets() == 0))
                return "rtp_header_or_payload_size";

            const auto nalType = H264::ParseNaluType(incoming.payload()[0]);
            auto parsed = depacketizer.Parse(incoming.PayloadBuffer());
            if (!parsed || parsed->video_payload.empty())
                return "depacketize";
            const auto fixed = tracker.CopyAndFixBitstream(
                {parsed->video_payload.cdata(), parsed->video_payload.size()}, &parsed->video_header);
            if (fixed.action != Tracker::kInsert)
                return "reassemble_h264";
            if (fixed.bitstream.size() > maxAccessUnitBytes - frame.size())
                return "reconstructed_access_unit_too_large";
            frame.insert(frame.end(), fixed.bitstream.cdata(), fixed.bitstream.cdata() + fixed.bitstream.size());

            ++sequence;
            ++stats.packets;
            stats.fragmentedPackets += nalType == H264::kFuA;
            stats.aggregatedPackets += nalType == H264::kStapA;
            stats.maxPayloadBytes = std::max(stats.maxPayloadBytes, static_cast<uint32_t>(incoming.payload_size()));
        }
        if (frame.empty() || !writeFrame(context, frame.data(), frame.size()))
            return "write_frame";
        ++stats.frames;
        return nullptr;
    }
};

}

const char *miniremoteM0H264RtpRoundTrip(const uint8_t *annexB, size_t size,
                                       MiniRemoteM0WriteFrame writeFrame, void *context,
                                       MiniRemoteM0RtpStats *stats)
{
    if (!stats)
        return "invalid_argument";
    *stats = {};
    if (!annexB || !size || size > miniRemoteM0MaxH264InputBytes || !writeFrame)
        return "invalid_input_size";

    const auto nalUnits = H264::FindNaluIndices({annexB, size});
    if (nalUnits.empty() || nalUnits.front().start_offset != 0 || !nalUnits.front().payload_size
        || H264::ParseNaluType(annexB[nalUnits.front().payload_start_offset]) != H264::kAud)
        return "expected_annex_b_starting_with_aud";

    Loopback loopback{*stats, {}, {}};
    size_t accessUnitStart = 0;
    bool hasSlice = false;
    for (const auto &nal : nalUnits) {
        if (!nal.payload_size)
            return "empty_nal_unit";
        const auto type = H264::ParseNaluType(annexB[nal.payload_start_offset]);
        if (type == H264::kAud && nal.start_offset != 0) {
            if (!hasSlice)
                return "missing_slice";
            if (const char *error = loopback.transfer(annexB + accessUnitStart, nal.start_offset - accessUnitStart,
                                                      writeFrame, context))
                return error;
            accessUnitStart = nal.start_offset;
            hasSlice = false;
        }
        hasSlice |= type == H264::kSlice || type == H264::kIdr;
    }
    if (!hasSlice)
        return "missing_slice";
    return loopback.transfer(annexB + accessUnitStart, size - accessUnitStart, writeFrame, context);
}
