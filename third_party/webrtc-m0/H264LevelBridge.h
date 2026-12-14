#pragma once

#ifdef MINIREMOTE_M0_RTC_EXPORTS
#define MINIREMOTE_M0_RTC_API __declspec(dllexport)
#else
#define MINIREMOTE_M0_RTC_API __declspec(dllimport)
#endif

extern "C" MINIREMOTE_M0_RTC_API int miniremoteM0H264AnswerLevel(
    const char *localProfileLevelId, const char *offeredProfileLevelId, int allowAsymmetry);
