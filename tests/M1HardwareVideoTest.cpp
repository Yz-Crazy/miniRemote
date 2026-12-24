#include "media/HardwareVideo.h"
#include "M1H264Sample.h"

#ifdef __APPLE__
#include <VideoToolbox/VideoToolbox.h>
#endif
#include <QByteArray>
#include <QDebug>
#include <QSize>
#include <cstring>
#include <memory>

namespace {

bool checkRed(void *context, int width, int height, const uint8_t *luma, int stride, const uint8_t *uv, int uvStride)
{
    return QSize(width, height) == *static_cast<QSize *>(context) && luma && uv && stride >= width && uvStride >= width &&
           luma[0] > 65 && luma[0] < 100 && uv[0] < 120 && uv[1] > 200;
}

bool fillRed(void *, uint8_t *luma, int stride, uint8_t *uv, int uvStride)
{
    for (int row = 0; row < 180; ++row)
        std::memset(luma + row * stride, 81, 320);
    for (int row = 0; row < 90; ++row) {
        for (int col = 0; col < 320; col += 2) {
            uv[row * uvStride + col] = 90;
            uv[row * uvStride + col + 1] = 240;
        }
    }
    return true;
}

bool saveKey(void *context, const uint8_t *data, size_t size, bool key)
{
    if (!key || !size || size > MaxH264FrameBytes)
        return false;
    *static_cast<QByteArray *>(context) = QByteArray(reinterpret_cast<const char *>(data), qsizetype(size));
    return true;
}

}

int main()
{
    const auto &api = remote::hardwareVideo();
    using Handle = std::unique_ptr<void, void (*)(void *)>;
    Handle decoder(api.openDecoder(), api.closeDecoder);
    if (!decoder) {
#ifdef __APPLE__
        if (VTIsHardwareDecodeSupported(kCMVideoCodecType_H264)) {
            qCritical() << "FAIL: VideoToolbox reports H.264 support but cannot open High 4.2 hardware session";
            return 1;
        }
#endif
        qInfo() << "NOT_RUN: no H.264 hardware decoder";
        return 77;
    }
    const auto decode = [&](const QByteArray &bytes, QSize expected = QSize(320, 180)) {
        return api.decode(decoder.get(), reinterpret_cast<const uint8_t *>(bytes.constData()),
                          size_t(bytes.size()), &expected, checkRed);
    };
    const auto key = remote::test::redIdr320x180();
    const auto larger = QByteArray::fromHex("000000010910000000016764002aacb201405ff2e0220000030002000003"
        "00f11e3064900000000168ebc3cb22c000000165888404bffee8c9fccb2b"
        "2fe3d437b34629b349a71cc23d1d30eaf51ca3e4368c45e5110c00000300"
        "000300000300c003a02c69759100dd780000064800d784b426a1d41701a8"
        "1de2823a853080100000030000030000030000030000030016f1");
    const auto delta = QByteArray::fromHex("000000010930000001419a3b109ffdf100009780");
    if (decode({}) || decode(QByteArray::fromHex("000001")) || !decode(key) || !decode(delta) || !decode(key)) {
        qCritical() << "FAIL: H.264 High 4.2 IDR/P/IDR decode or invalid input handling";
        return 1;
    }
    qInfo() << "PASS: H.264 High 4.2 320x180 red IDR/P/IDR";
    if (!decode(larger, QSize(640, 360)) || !decode(key) || !decode(delta)) {
        qCritical() << "FAIL: hardware decoder resolution change";
        return 1;
    }
    qInfo() << "PASS: hardware decoder 320x180 -> 640x360 -> 320x180";
    if (api.openEncoder && remote::supportsHardwareVideo(true)) {
        Handle encoder(api.openEncoder(320, 180, 30, 500000), api.closeEncoder);
        QByteArray packet;
        if (!encoder || !api.encode(encoder.get(), 30, 500000, true, &packet, fillRed, saveKey) ||
            !decode(packet) || !api.encode(encoder.get(), 60, 800000, true, &packet, fillRed, saveKey) ||
            !decode(packet)) {
            qCritical() << "FAIL: NVENC/NVDEC loopback";
            return 1;
        }
        qInfo() << "PASS: NVENC/NVDEC loopback and rate update";
    }
    return 0;
}
