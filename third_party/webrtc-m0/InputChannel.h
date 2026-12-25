#pragma once

#include "VideoBridge.h"
#include "api/data_channel_interface.h"
#include "api/peer_connection_interface.h"
#include "rtc_base/copy_on_write_buffer.h"

#include <algorithm>
#include <deque>

namespace miniremote {

class InputChannel final : public webrtc::DataChannelObserver {
public:
    explicit InputChannel(bool motion) : motion_(motion) {}

    bool open(webrtc::PeerConnectionInterface &peer, bool receiving)
    {
        receiving_ = receiving;
        webrtc::DataChannelInit init;
        init.negotiated = true;
        init.id = motion_ ? 1 : 0;
        init.ordered = !motion_;
        if (motion_)
            init.maxRetransmits = 0;
        auto result = peer.CreateDataChannelOrError(motion_ ? "motion" : "control", &init);
        if (!result.ok())
            return false;
        channel_ = result.MoveValue();
        channel_->RegisterObserver(this);
        return true;
    }

    void close()
    {
        if (channel_)
            channel_->UnregisterObserver();
        channel_ = nullptr;
        pending_.clear();
    }

    int status() const
    {
        if (!channel_ || failed_)
            return -1;
        const auto state = channel_->state();
        if (state == webrtc::DataChannelInterface::kConnecting)
            return 0;
        return state == webrtc::DataChannelInterface::kOpen ? 1 : -1;
    }

    bool send(const RemoteInputPacket &packet)
    {
        if (receiving_ || status() != 1 || channel_->buffered_amount() >= Capacity * packet.bytes.size())
            return false;
        return channel_->Send(webrtc::DataBuffer(webrtc::CopyOnWriteBuffer(packet.bytes), true));
    }

    bool read(RemoteInputPacket &packet)
    {
        if (failed_ || pending_.empty())
            return false;
        packet = pending_.front();
        pending_.pop_front();
        return true;
    }

    void OnStateChange() override {}

    void setWakeup(RemoteVideoWakeup wakeup, void *context)
    {
        wakeup_ = wakeup;
        context_ = context;
    }

    void OnMessage(const webrtc::DataBuffer &buffer) override
    {
        RemoteInputPacket packet{motion_, {}};
        if (failed_ || !receiving_ || !buffer.binary || buffer.size() != packet.bytes.size() ||
            (!motion_ && pending_.size() >= Capacity)) {
            failed_ = true;
            return;
        }
        if (pending_.size() >= Capacity)
            pending_.pop_front();
        std::copy(buffer.data.begin(), buffer.data.end(), packet.bytes.begin());
        pending_.push_back(packet);
        if (wakeup_)
            wakeup_(context_);
    }

private:
    static constexpr size_t Capacity = 64;
    const bool motion_;
    bool receiving_ = false;
    bool failed_ = false;
    RemoteVideoWakeup wakeup_ = nullptr;
    void *context_ = nullptr;
    webrtc::scoped_refptr<webrtc::DataChannelInterface> channel_;
    std::deque<RemoteInputPacket> pending_;
};

}
