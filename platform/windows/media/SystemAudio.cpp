#include "SystemAudio.h"
#include "rtc/VideoPeer.h"
#include "WasapiLoopback.h"

#include <QCoreApplication>
#include <QNetworkInterface>

namespace remote {
namespace {

QString deviceError(const LoopbackResult &result)
{
    if (SUCCEEDED(result.code))
        return {};
    return QCoreApplication::translate("SystemAudio", "系统声音设备错误：%1（0x%2）。")
        .arg(QString::fromLatin1(result.operation)).arg(quint32(result.code), 8, 16, QLatin1Char('0'));
}

}

QString captureSystemAudio(VideoPeer &peer, const QHostAddress &address, const std::function<bool()> &active)
{
    if (address.isLoopback() || QNetworkInterface::allAddresses().contains(address))
        return QCoreApplication::translate("SystemAudio", "同机播放会产生回声，请关闭系统声音共享后重连。");
    if (!active())
        return {};
    bool ok = true;
    const auto result = captureLoopback([&] { return ok && active(); },
        [&](const AudioFrames::Block &block, bool) {
            if (ok && active())
                ok = peer.sendAudio(block);
        });
    return ok ? deviceError(result) : QCoreApplication::translate("SystemAudio", "无法发送系统声音。");
}

QString playSystemAudio(VideoPeer &peer, const QHostAddress &, const std::function<bool()> &active)
{
    if (!active())
        return {};
    bool ok = true;
    const auto result = playAudio([&] { return ok && active(); }, [&](AudioFrames::Block &block) {
        if (!active())
            return false;
        ok = peer.readAudio(block);
        return ok;
    });
    return ok ? deviceError(result) : QCoreApplication::translate("SystemAudio", "无法接收系统声音。");
}

}
