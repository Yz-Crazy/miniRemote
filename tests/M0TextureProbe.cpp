#include "M0TextureSequence.h"
#include "M0H264Replay.h"

#include <QCommandLineParser>
#include <QGuiApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QScreen>
#include <QShortcut>
#include <QTimer>
#include <QtQuick/qsgtexture_platform.h>

#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#ifdef MINIREMOTE_NVDEC
#include "M0Nvdec.h"
#endif

#include <cstdio>
#include <memory>

namespace {

using namespace remote::m0;
using Microsoft::WRL::ComPtr;

constexpr QSize fixtureSize(1920, 1080);

qint64 counter()
{
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

struct Measurement {
    TextureSequence sequence;
    QList<QByteArrayView> frames;
    qint64 transferTicks = 0;
    qint64 lastTransfer = 0;
    qint64 start = 0;
    int busy = 0;
    bool completed = false;
    QString adapter;
    QString error;
    HRESULT code = S_OK;

    void fail(const char *operation, HRESULT result = E_FAIL)
    {
        error = QString::fromLatin1(operation);
        code = result;
        QMetaObject::invokeMethod(qApp, &QCoreApplication::quit, Qt::QueuedConnection);
    }
};

struct Texture {
    ComPtr<ID3D11Texture2D> image;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11Query> finished;
    std::unique_ptr<QSGTexture> wrapper;
};

class TextureNode final : public QSGNode {
public:
    HRESULT initialize(QQuickWindow *window, Measurement &sample)
    {
        auto *renderer = window->rendererInterface();
        if (renderer->graphicsApi() != QSGRendererInterface::Direct3D11)
            return DXGI_ERROR_UNSUPPORTED;
        auto *device = static_cast<ID3D11Device *>(renderer->getResource(window, QSGRendererInterface::DeviceResource));
        if (!device)
            return E_POINTER;
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIAdapter1> adapter1;
        DXGI_ADAPTER_DESC1 description{};
        HRESULT result = device->QueryInterface(IID_PPV_ARGS(&dxgi));
        if (FAILED(result) || FAILED(result = dxgi->GetAdapter(&adapter))
            || FAILED(result = adapter.As(&adapter1)) || FAILED(result = adapter1->GetDesc1(&description)))
            return result;
        sample.adapter = QString::fromWCharArray(description.Description);
        if (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            return DXGI_ERROR_UNSUPPORTED;

        ComPtr<ID3D11DeviceContext> immediate;
        device->GetImmediateContext(&immediate);
        if (FAILED(result = immediate.As(&context)))
            return result;
        D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
        result = device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options));
        if (FAILED(result) || !options.ClearView)
            return FAILED(result) ? result : DXGI_ERROR_UNSUPPORTED;

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = fixtureSize.width();
        desc.Height = fixtureSize.height();
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        const D3D11_QUERY_DESC query{D3D11_QUERY_EVENT, 0};
        for (auto &texture : textures) {
            result = device->CreateTexture2D(&desc, nullptr, &texture.image);
            if (FAILED(result) || FAILED(result = device->CreateRenderTargetView(texture.image.Get(), nullptr, &texture.target))
                || FAILED(result = device->CreateQuery(&query, &texture.finished)))
                return result;
            texture.wrapper.reset(QNativeInterface::QSGD3D11Texture::fromNative(texture.image.Get(), window, fixtureSize));
            if (!texture.wrapper)
                return E_FAIL;
        }
#ifdef MINIREMOTE_NVDEC
        if (!sample.frames.isEmpty()) {
            std::array<ID3D11Texture2D *, textureCount> images{};
            for (int index = 0; index < textureCount; ++index)
                images[index] = textures[index].image.Get();
            if (!decoder.initialize(adapter.Get(), images)) {
                sample.fail(qPrintable(decoder.error));
                return E_FAIL;
            }
        }
#endif
        quad.setTexture(textures.front().wrapper.get());
        quad.setFlag(QSGNode::OwnedByParent, false);
        appendChildNode(&quad);
        return S_OK;
    }

    void draw(Measurement &sample, int frameId, const QRectF &bounds)
    {
        QRectF target(QPointF(), QSizeF(fixtureSize).scaled(bounds.size(), Qt::KeepAspectRatio));
        target.moveCenter(bounds.center());
        quad.setRect(target);
        auto &sequence = sample.sequence;
        if (frameId == sequence.currentFrame)
            return;
        const int next = sequence.availableTexture([&](int index) {
            const auto result = context->GetData(textures[index].finished.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if (FAILED(result))
                sample.fail("query_texture_completion", result);
            return result == S_OK;
        });
        if (!sample.error.isEmpty())
            return;
        if (next < 0) {
            ++sample.busy;
            return;
        }

        auto &texture = textures[next];
#ifdef MINIREMOTE_NVDEC
        if (!sample.frames.isEmpty()) {
            const auto before = counter();
            if (!decoder.write(sample.frames.at(frameId), next)) {
                sample.fail(qPrintable(decoder.error));
                return;
            }
            sample.lastTransfer = counter();
            sample.transferTicks += sample.lastTransfer - before;
        } else
#endif
            drawSynthetic(texture, frameId);
        if (sequence.currentTexture >= 0)
            context->End(textures[sequence.currentTexture].finished.Get());
        quad.setTexture(texture.wrapper.get());
        sequence.select(next, frameId);
    }

private:
    void drawSynthetic(Texture &texture, int frameId)
    {
        const float background[]{0.02f, 0.06f, 0.12f, 1.f};
        const float accent[]{0.05f, 0.72f, 0.92f, 1.f};
        const float black[]{0.f, 0.f, 0.f, 1.f};
        const float white[]{1.f, 1.f, 1.f, 1.f};
        context->ClearRenderTargetView(texture.target.Get(), background);
        const int left = frameId * 12 % (fixtureSize.width() - 96);
        const D3D11_RECT bar{left, 0, left + 96, fixtureSize.height()};
        context->ClearView(texture.target.Get(), accent, &bar, 1);
        const int cellWidth = fixtureSize.width() / (markerCells + 4);
        for (int cell = 0; cell < markerCells; ++cell) {
            const int start = (cell + 2) * cellWidth;
            const D3D11_RECT rect{start, 444, start + cellWidth, 636};
            context->ClearView(texture.target.Get(), whiteCell(frameId, cell) ? white : black, &rect, 1);
        }
    }

    ComPtr<ID3D11DeviceContext1> context;
    std::array<Texture, textureCount> textures;
#ifdef MINIREMOTE_NVDEC
    NvdecReplay decoder;
#endif
    QSGSimpleTextureNode quad;
};

class Fixture final : public QQuickItem {
public:
    Fixture(QQuickItem *parent, Measurement &measurement) : QQuickItem(parent), sample(measurement)
    {
        setFlag(ItemHasContents);
    }

    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) override
    {
        auto *node = static_cast<TextureNode *>(oldNode);
        if (!sample.error.isEmpty() || sample.completed)
            return node;
        if (!node) {
            if (sample.start) {
                sample.fail("scene_graph_recreated");
                return nullptr;
            }
            auto created = std::make_unique<TextureNode>();
            const auto result = created->initialize(window(), sample);
            if (FAILED(result)) {
                if (sample.error.isEmpty())
                    sample.fail("initialize_d3d11_textures", result);
                return nullptr;
            }
            node = created.release();
            sample.start = counter();
        }
        const auto elapsed = counter() - sample.start;
        const int frameId = sample.frames.isEmpty() ? sample.sequence.frameAt(elapsed) : replayFrameAt(sample.sequence, elapsed);
        if (frameId < 0) {
            sample.completed = true;
            QTimer::singleShot(500, qApp, &QCoreApplication::quit);
        } else {
            node->draw(sample, frameId, boundingRect());
        }
        return node;
    }

private:
    Measurement &sample;
};

}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCommandLineParser parser;
    parser.setApplicationDescription("Display a local 1080p120 D3D11 texture fixture. Esc cancels the sample.");
    const auto help = parser.addHelpOption();
    const QCommandLineOption duration("seconds", "Sample for 1 to 120 seconds.", "seconds", "10");
    parser.addOption(duration);
#ifdef MINIREMOTE_NVDEC
    const QCommandLineOption input("h264", "Replay 120 High 5.1 Annex B frames with NVDEC.", "file");
    parser.addOption(input);
#endif
    if (!parser.parse(app.arguments())) {
        std::fprintf(stderr, "%s\n", qPrintable(parser.errorText()));
        return 2;
    }
    if (parser.isSet(help)) {
        std::puts(qPrintable(parser.helpText()));
        return 0;
    }
#ifdef MINIREMOTE_NVDEC
    const bool replay = parser.isSet(input);
#else
    constexpr bool replay = false;
#endif
    if (replay && parser.isSet(duration)) {
        std::fputs("--h264 uses exactly one second of source frames; omit --seconds\n", stderr);
        return 2;
    }
    const int seconds = replay ? 1 : parser.value(duration).toInt();
    if (seconds < 1 || seconds > 120 || !parser.positionalArguments().isEmpty()) {
        std::fputs("Expected --seconds 1..120\n", stderr);
        return 2;
    }

    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    Measurement sample{TextureSequence(frequency.QuadPart, seconds)};
#ifdef MINIREMOTE_NVDEC
    QByteArray stream;
    if (replay) {
        QFile file(parser.value(input));
        if (!file.open(QIODevice::ReadOnly) || file.size() > maxReplayBytes) {
            std::fputs("Cannot open H.264 fixture or file exceeds 16 MiB\n", stderr);
            return 2;
        }
        stream = file.read(maxReplayBytes + 1);
        sample.frames = replayFrames(stream);
        if (file.error() != QFile::NoError || sample.frames.isEmpty()) {
            std::fputs("Expected 120 High 5.1 Annex B frames with AUDs and one initial IDR\n", stderr);
            return 2;
        }
    }
#endif
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D11);
    QJsonObject report{{"case", "m0_d3d11_texture"}, {"source", "synthetic_rgba"}, {"target_fps", fixtureFps},
                       {"width", fixtureSize.width()}, {"height", fixtureSize.height()}, {"requested_seconds", seconds},
                       {"qpc_frequency", qint64(frequency.QuadPart)}, {"display_fps_status", "NOT_RUN"}};
    {
        QQuickWindow window;
        window.setTitle("miniRemote M0 D3D11 texture probe — Esc to stop");
        auto *fixture = new Fixture(window.contentItem(), sample);
        const auto resize = [fixture, &window] { fixture->setSize(window.contentItem()->size()); };
        QObject::connect(window.contentItem(), &QQuickItem::widthChanged, fixture, resize);
        QObject::connect(window.contentItem(), &QQuickItem::heightChanged, fixture, resize);
        QObject::connect(&window, &QQuickWindow::frameSwapped, &window, [&] {
            if (sample.start)
                sample.sequence.recordSwap(counter(), sample.start);
        }, Qt::DirectConnection);
        QObject::connect(&window, &QQuickWindow::sceneGraphError, &window, [&](auto, const QString &message) {
            report.insert("scene_graph_error", message);
            app.quit();
        });
        QShortcut escape(Qt::Key_Escape, &window, &QCoreApplication::quit);
        QTimer timer;
        timer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&timer, &QTimer::timeout, fixture, &QQuickItem::update);
        timer.start(4);
        QTimer::singleShot((seconds + 5) * 1000, &window, &QCoreApplication::quit);
        window.showFullScreen();
        resize();
        report.insert("screen_hz", window.screen()->refreshRate());
        app.exec();
    }

    const auto &sequence = sample.sequence;
    if (replay) {
        report.insert("case", "m0_nvdec_texture");
        report.insert("source", "h264_annex_b");
        report.insert("transferred_frames", sequence.currentFrame + 1);
        report.insert("rgba_gpu_copies", sequence.currentFrame + 1);
        report.insert("decode_and_transfer_ms", 1000.0 * sample.transferTicks / frequency.QuadPart);
        if (sample.lastTransfer)
            report.insert("last_transfer_ms", 1000.0 * (sample.lastTransfer - sample.start) / frequency.QuadPart);
        if (sample.completed && sample.error.isEmpty() && (sequence.currentFrame != fixtureFps - 1
            || sequence.swaps.size() != fixtureFps))
            sample.error = "incomplete_nvdec_replay";
    }
    if (report.contains("scene_graph_error"))
        sample.error = "scene_graph_error";
    if (sample.error.isEmpty() && !sample.completed)
        sample.error = "cancelled_or_timed_out";
    if (sample.error.isEmpty() && (!sequence.reuses || !sequence.inWindowSwaps))
        sample.error = "no_texture_reuse_or_swap";
    QJsonArray swaps;
    for (const auto &swap : sequence.swaps)
        swaps.append(QJsonArray{swap.frameId, qint64(swap.ticks)});
    report.insert("status", sample.error.isEmpty() ? "PASS" : "FAIL");
    if (sample.start)
        report.insert("backend", "d3d11");
    report.insert("adapter", sample.adapter);
    report.insert("start_qpc", sample.start);
    report.insert("texture_reuses", sequence.reuses);
    report.insert("pool_busy_updates", sample.busy);
    report.insert("unique_qt_swaps", sequence.inWindowSwaps);
    report.insert("swap_frame_id_qpc", swaps);
    if (sample.completed)
        report.insert("unique_qt_swap_fps", double(sequence.inWindowSwaps) / seconds);
    if (!sample.error.isEmpty())
        report.insert("operation", sample.error);
    if (FAILED(sample.code))
        report.insert("hresult", QStringLiteral("0x%1").arg(quint32(sample.code), 8, 16, QLatin1Char('0')));
    std::puts(QJsonDocument(report).toJson(QJsonDocument::Compact).constData());
    return sample.error.isEmpty() ? 0 : 1;
}
