#include "H264LevelBridge.h"

#include "api/rtp_parameters.h"
#include "api/video_codecs/h264_profile_level_id.h"
#include "media/base/sdp_video_format_utils.h"

#include <cstring>

int miniremoteM0H264AnswerLevel(const char *localProfileLevelId, const char *offeredProfileLevelId,
                               int allowAsymmetry)
{
    constexpr char hexDigits[] = "0123456789abcdefABCDEF";
    if (!localProfileLevelId || !offeredProfileLevelId
        || std::strlen(localProfileLevelId) != 6 || std::strspn(localProfileLevelId, hexDigits) != 6
        || std::strlen(offeredProfileLevelId) != 6 || std::strspn(offeredProfileLevelId, hexDigits) != 6)
        return -1;

    const auto localProfile = webrtc::ParseH264ProfileLevelId(localProfileLevelId);
    const auto offeredProfile = webrtc::ParseH264ProfileLevelId(offeredProfileLevelId);
    if (!localProfile || !offeredProfile || localProfile->profile != offeredProfile->profile)
        return -1;

    const char *asymmetry = allowAsymmetry ? "1" : "0";
    const webrtc::CodecParameterMap local{{"profile-level-id", localProfileLevelId},
                                         {"level-asymmetry-allowed", asymmetry}};
    const webrtc::CodecParameterMap offer{{"profile-level-id", offeredProfileLevelId},
                                         {"level-asymmetry-allowed", asymmetry}};
    webrtc::CodecParameterMap answer;
    webrtc::H264GenerateProfileLevelIdForAnswer(local, offer, &answer);
    const auto answerId = answer.find("profile-level-id");
    if (answerId == answer.end())
        return -1;
    const auto profileLevel = webrtc::ParseH264ProfileLevelId(answerId->second.c_str());
    return profileLevel ? static_cast<int>(profileLevel->level) : -1;
}
