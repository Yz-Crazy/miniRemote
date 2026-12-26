#include "SystemAudio.h"
#include "rtc/VideoPeer.h"

#include <QCoreApplication>
#include <QScopeGuard>
#include <cstring>

namespace remote {
namespace {

QString deviceError(const char *operation, OSStatus status)
{
    return QCoreApplication::translate("SystemAudio", "系统声音播放设备错误：%1（%2）。")
        .arg(QString::fromLatin1(operation)).arg(status);
}

void refill(void *context, AudioQueueRef queue, AudioQueueBufferRef buffer)
{
    auto &playback = *static_cast<MacAudioPlayback *>(context);
    if (!playback.fill(*buffer))
        return;
    const auto status = AudioQueueEnqueueBuffer(queue, buffer, 0, nullptr);
    if (status != noErr)
        playback.error = deviceError("AudioQueueEnqueueBuffer", status);
    else
        playback.deadline.setRemainingTime(1000, Qt::PreciseTimer);
}

}

AudioStreamBasicDescription MacAudioPlayback::format()
{
    constexpr UInt32 bytesPerFrame = AudioFrames::channels * sizeof(std::int16_t);
    return {AudioFrames::sampleRate, kAudioFormatLinearPCM,
            kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked,
            bytesPerFrame, 1, bytesPerFrame, AudioFrames::channels, 16, 0};
}

bool MacAudioPlayback::fill(AudioQueueBuffer &buffer)
{
    buffer.mAudioDataByteSize = 0;
    if (!error.isEmpty() || !active())
        return false;
    AudioFrames::Block block{};
    if (buffer.mAudioDataBytesCapacity < sizeof(block) || !peer.readAudio(block)) {
        error = QCoreApplication::translate("SystemAudio", "无法接收系统声音。");
        return false;
    }
    if (!active())
        return false;
    std::memcpy(buffer.mAudioData, block.data(), sizeof(block));
    buffer.mAudioDataByteSize = sizeof(block);
    return true;
}

QString playSystemAudio(VideoPeer &peer, const QHostAddress &, const std::function<bool()> &active)
{
    if (!active())
        return {};
    MacAudioPlayback playback{peer, active};
    const auto format = MacAudioPlayback::format();
    AudioQueueRef queue = nullptr;
    auto status = AudioQueueNewOutput(&format, refill, &playback, CFRunLoopGetCurrent(),
                                      kCFRunLoopDefaultMode, 0, &queue);
    if (status != noErr)
        return deviceError("AudioQueueNewOutput", status);
    const auto dispose = qScopeGuard([&] { AudioQueueDispose(queue, true); });
    for (int index = 0; index < 3; ++index) {
        if (!active())
            return {};
        AudioQueueBufferRef buffer = nullptr;
        status = AudioQueueAllocateBuffer(queue, sizeof(AudioFrames::Block), &buffer);
        if (status != noErr)
            return deviceError("AudioQueueAllocateBuffer", status);
        refill(&playback, queue, buffer);
        if (!playback.error.isEmpty())
            return playback.error;
    }
    if (!active())
        return {};
    status = AudioQueueStart(queue, nullptr);
    if (status != noErr)
        return deviceError("AudioQueueStart", status);
    while (active() && playback.error.isEmpty()) {
        if (playback.deadline.hasExpired())
            return QCoreApplication::translate("SystemAudio", "系统声音播放设备无响应。");
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, true);
    }
    return playback.error;
}

}
