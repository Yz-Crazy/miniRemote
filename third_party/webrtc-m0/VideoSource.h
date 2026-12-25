#pragma once

#include "api/jsep.h"
#include "api/video/i420_buffer.h"
#include "api/video/video_broadcaster.h"
#include "api/video/video_frame.h"
#include "pc/video_track_source.h"
#include "rtc_base/time_utils.h"

#include <memory>
#include <string>

namespace miniremote {

class Source : public webrtc::VideoTrackSource {
public:
    Source() : VideoTrackSource(false) {}

    void tick(const webrtc::scoped_refptr<webrtc::VideoFrameBuffer> &buffer)
    {
        broadcaster.OnFrame(webrtc::VideoFrame::Builder()
            .set_video_frame_buffer(buffer)
            .set_timestamp_us(webrtc::TimeMicros())
            .build());
    }

private:
    webrtc::VideoSourceInterface<webrtc::VideoFrame> *source() override { return &broadcaster; }
    webrtc::VideoBroadcaster broadcaster;
};

struct CreateDescription : webrtc::CreateSessionDescriptionObserver {
    void OnSuccess(webrtc::SessionDescriptionInterface *value) override { description.reset(value); finished = true; }
    void OnFailure(webrtc::RTCError error) override { failure = error.message(); finished = true; }
    std::string failure;
    std::unique_ptr<webrtc::SessionDescriptionInterface> description;
    bool finished = false;
};

struct SetDescription : webrtc::SetSessionDescriptionObserver {
    void OnSuccess() override { success = true; finished = true; }
    void OnFailure(webrtc::RTCError error) override { failure = error.message(); finished = true; }
    std::string failure;
    bool finished = false;
    bool success = false;
};

}
