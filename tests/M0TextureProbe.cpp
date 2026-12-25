#include "M0TextureSequence.h"
#include "M0H264Replay.h"
#include "M0LiveFrames.h"

#include <QCommandLineParser>
#include <QGuiApplication>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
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

constexpr QSize defaultSize(1920, 1080);

qint64 counter()
{
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

#ifdef MINIREMOTE_NVDEC
int decodeBenchmark(const QList<QByteArrayView> &frames, qint64 frequency, QSize size)
{
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc{};
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        for (UINT index = 0; ; ++index) {
            if (FAILED(factory->EnumAdapters1(index, adapter.ReleaseAndGetAddressOf())))
                break;
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && desc.VendorId == 0x10de
                && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
                break;
            adapter.Reset();
        }
    }
    NvdecReplay decoder(size);
    QJsonObject report{{"status", "FAIL"}};
    if (!adapter) {
        report.insert("operation", "find_nvidia_adapter");
    } else {
        if (decoder.initializeDecoder(adapter.Get()))
            report = measureDecode(frames, frequency, [&](QByteArrayView frame) { return decoder.decodeOnly(frame); }, counter);
        report.insert("adapter", QString::fromWCharArray(desc.Description));
        if (!decoder.error.isEmpty())
            report.insert("operation", decoder.error);
    }
    report.insert("case", "m0_nvdec_decode_only");
    std::puts(QJsonDocument(report).toJson(QJsonDocument::Compact).constData());
    return report.value("status").toString() == "PASS" ? 0 : 1;
}
#endif

struct Measurement {
    TextureSequence sequence;
    QSize size;
    QList<QByteArrayView> frames;
    LiveFrames *live = nullptr;
    QProcess *peer = nullptr;
    bool initialized = false;
    bool a2 = false;
    bool feedback = false;
    QJsonArray decodeStarts;
    QJsonArray transfers;
    QJsonArray submittedFrames;
    bool latest = false;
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
    const QSize fixtureSize;

public:
    explicit TextureNode(QSize size) : fixtureSize(size) {}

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
        if (sample.live || !sample.frames.isEmpty()) {
            std::array<ID3D11Texture2D *, textureCount> images{};
            for (int index = 0; index < textureCount; ++index)
                images[index] = textures[index].image.Get();
            if (!decoder.initialize(adapter.Get(), images)) {
                sample.fail(qPrintable(decoder.error));
                return E_FAIL;
            }
        }
#endif
        quad.setFlag(QSGNode::OwnedByParent, false);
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
        if (sample.live || !sample.frames.isEmpty()) {
            auto transfer = [&](QByteArrayView bytes) {
                const auto before = counter();
                if (!decoder.write(bytes, next))
                    return false;
                sample.lastTransfer = counter();
                if (sample.live) {
                    sample.decodeStarts.append(before);
                    sample.transfers.append(sample.lastTransfer);
                }
                sample.transferTicks += sample.lastTransfer - before;
                return true;
            };
            const bool success = sample.live ? sample.live->consumeForRender(sample.latest, transfer)
                                             : transfer(sample.frames.at(frameId));
            if (!success) {
                sample.fail(qPrintable(decoder.error));
                return;
            }
            if (sample.live) {
                frameId = int(sample.transfers.size()) - 1;
                sample.submittedFrames.append(frameId);
            }
        } else
#endif
            drawSynthetic(texture, frameId, sample.a2, sample.feedback);
        if (sequence.currentTexture >= 0)
            context->End(textures[sequence.currentTexture].finished.Get());
        quad.setTexture(texture.wrapper.get());
        if (!quad.parent())
            appendChildNode(&quad);
        sequence.select(next, frameId);
    }

private:
    void drawSynthetic(Texture &texture, int frameId, bool a2, bool feedback)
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
        if (a2) {
            // Same scan line as the ID, two complementary cells at the left.
            const D3D11_RECT first{0, 444, cellWidth, 636};
            const D3D11_RECT second{cellWidth, 444, 2 * cellWidth, 636};
            context->ClearView(texture.target.Get(), feedback ? white : black, &first, 1);
            context->ClearView(texture.target.Get(), feedback ? black : white, &second, 1);
        }
        for (int cell = 0; cell < markerCells; ++cell) {
            const int start = (cell + 2) * cellWidth;
            const D3D11_RECT rect{start, 444, start + cellWidth, 636};
            context->ClearView(texture.target.Get(), whiteCell(frameId, cell) ? white : black, &rect, 1);
        }
    }

    ComPtr<ID3D11DeviceContext1> context;
    std::array<Texture, textureCount> textures;
#ifdef MINIREMOTE_NVDEC
    NvdecReplay decoder{fixtureSize};
#endif
    QSGSimpleTextureNode quad;
};

class Fixture final : public QQuickItem {
public:
    Fixture(QQuickItem *parent, Measurement &measurement) : QQuickItem(parent), sample(measurement)
    {
        setFlag(ItemHasContents);
        if (sample.a2)
            forceActiveFocus();
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (!sample.a2 || event->key() != Qt::Key_Space) {
            QQuickItem::keyPressEvent(event);
            return;
        }
        if (!event->isAutoRepeat()) {
            // updatePaintNode reads the flag during Qt Quick's synchronized phase.
            sample.feedback = !sample.feedback;
            update();
        }
        event->accept();
    }

    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) override
    {
        auto *node = static_cast<TextureNode *>(oldNode);
        if (!sample.error.isEmpty() || sample.completed)
            return node;
        if (!node) {
            if (sample.initialized) {
                sample.fail("scene_graph_recreated");
                return nullptr;
            }
            auto created = std::make_unique<TextureNode>(sample.size);
            const auto result = created->initialize(window(), sample);
            if (FAILED(result)) {
                if (sample.error.isEmpty())
                    sample.fail("initialize_d3d11_textures", result);
                return nullptr;
            }
            node = created.release();
            sample.initialized = true;
            if (sample.live) {
                QTimer::singleShot(0, sample.peer, [peer = sample.peer] { peer->start(); });
                return node;
            }
            sample.start = counter();
        }
        if (sample.live && sample.live->error) {
            sample.fail(sample.live->error);
            return node;
        }
        if (sample.live && !sample.start && !sample.live->arrivals.isEmpty())
            sample.start = sample.live->arrivals.first().toInteger();
        if (!sample.start)
            return node;
        const auto elapsed = counter() - sample.start;
        int frameId;
        if (sample.live) {
            if (!sample.live->ready.isEmpty())
                frameId = sample.sequence.currentFrame + 1;
            else if (!sample.live->stats.isEmpty() && elapsed >= sample.sequence.durationTicks)
                frameId = -1;
            else
                return node;
        } else {
            frameId = sample.frames.isEmpty() ? sample.sequence.frameAt(elapsed) : replayFrameAt(sample.sequence, elapsed);
        }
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
    const QCommandLineOption a2("a2", "Run a 150 s desktop fixture. Space toggles the feedback cells.");
    parser.addOption(a2);
#ifdef MINIREMOTE_NVDEC
    const QCommandLineOption input("h264", "Replay 120 High 5.1 Annex B frames with NVDEC.", "file");
    parser.addOption(input);
    const QCommandLineOption tier("tier", "Source tier: 1080p120, 1080p60 or 720p30.", "name", "1080p120");
    parser.addOption(tier);
    const QCommandLineOption live("live", "Stream --h264 through the sibling PeerConnection probe; save received bytes.", "received-file");
    parser.addOption(live);
    const QCommandLineOption encoding("encode-live", "Read newly encoded access units with --live.", "new-directory");
    parser.addOption(encoding);
    const QCommandLineOption decodeOnly("decode-only", "Measure unpaced NVDEC on --h264 without displaying frames.");
    parser.addOption(decodeOnly);
#endif
    if (!parser.parse(app.arguments())) {
        std::fprintf(stderr, "%s\n", qPrintable(parser.errorText()));
        return 2;
    }
    if (parser.isSet(help)) {
        std::puts(qPrintable(parser.helpText()));
        return 0;
    }
    QSize size = defaultSize;
    int fps = fixtureFps;
#ifdef MINIREMOTE_NVDEC
    const bool incremental = parser.isSet(encoding);
    if (incremental && (!parser.isSet(live) || parser.isSet(input) || parser.value(encoding).isEmpty()
                        || QFileInfo::exists(parser.value(encoding)))) {
        std::fputs("--encode-live requires --live, a new directory and no --h264\n", stderr);
        return 2;
    }
    const bool replay = parser.isSet(input) || incremental;
    const auto selected = parser.value(tier);
    if (parser.isSet(tier) && !replay) {
        std::fputs("--tier requires --h264 or --encode-live\n", stderr);
        return 2;
    }
    if (selected == "720p30") {
        size = QSize(1280, 720);
        fps = 30;
    } else if (selected == "1080p60") {
        fps = 60;
    } else if (selected != "1080p120") {
        std::fputs("Invalid --tier\n", stderr);
        return 2;
    }
    if (parser.isSet(decodeOnly) && (!replay || parser.isSet(live))) {
        std::fputs("--decode-only requires --h264 without --live\n", stderr);
        return 2;
    }
#else
    constexpr bool replay = false;
#endif
    const bool desktop = parser.isSet(a2);
    if (desktop && (replay || parser.isSet(duration))) {
        std::fputs("--a2 requires the default synthetic source and duration\n", stderr);
        return 2;
    }
    if (replay && parser.isSet(duration)) {
        std::fputs("Replay uses exactly 120 source frames; omit --seconds\n", stderr);
        return 2;
    }
    const int seconds = desktop ? 150 : replay ? replayFrameCount / fps : parser.value(duration).toInt();
    if (seconds < 1 || (!desktop && seconds > 120) || !parser.positionalArguments().isEmpty()) {
        std::fputs("Expected --seconds 1..120\n", stderr);
        return 2;
    }

    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    Measurement sample{TextureSequence(frequency.QuadPart, seconds, fps), size};
    sample.a2 = desktop;
#ifdef MINIREMOTE_NVDEC
    LiveFrames incoming;
    QProcess peer;
    if (parser.isSet(live)) {
        if (!replay || parser.value(live).isEmpty() || QFileInfo::exists(parser.value(live))) {
            std::fputs("--live requires --h264 and a new output file\n", stderr);
            return 2;
        }
        sample.live = &incoming;
        sample.peer = &peer;
        peer.setProgram(QCoreApplication::applicationDirPath() + "/remote-m0-h264-peer-probe.exe");
        peer.setArguments({"--tier", selected, incremental ? "--encode-live" : "--live",
                           parser.value(incremental ? encoding : input), parser.value(live)});
        peer.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        const auto drain = [&] {
            const auto chunk = peer.readAllStandardOutput();
            if (!chunk.isEmpty())
                incoming.appendTimed(chunk, counter);
        };
        QObject::connect(&peer, &QProcess::readyReadStandardOutput, &peer, drain);
        QObject::connect(&peer, &QProcess::errorOccurred, &peer, [&](auto) { incoming.fail("live_peer_process"); });
        QObject::connect(&peer, &QProcess::finished, &peer, [&, drain](int code, QProcess::ExitStatus status) {
            drain();
            if (code != 0 || status != QProcess::NormalExit)
                incoming.fail("live_peer_exit");
            else
                incoming.finish();
        });
    }
    QByteArray stream;
    if (parser.isSet(input)) {
        QFile file(parser.value(input));
        if (!file.open(QIODevice::ReadOnly) || file.size() > maxReplayBytes) {
            std::fputs("Cannot open H.264 fixture or file exceeds 16 MiB\n", stderr);
            return 2;
        }
        stream = file.read(maxReplayBytes + 1);
        sample.frames = replayFrames(stream, sample.live ? ReplayInput::Source : ReplayInput::Received);
        if (file.error() != QFile::NoError || sample.frames.isEmpty()) {
            std::fputs("Expected 120 High 5.1 Annex B frames with AUDs and one initial IDR\n", stderr);
            return 2;
        }
        if (parser.isSet(decodeOnly))
            return decodeBenchmark(sample.frames, frequency.QuadPart, size);
    }
#endif
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D11);
    QJsonObject report{{"case", "m0_d3d11_texture"}, {"source", "synthetic_rgba"}, {"target_fps", fps},
                       {"width", size.width()}, {"height", size.height()}, {"requested_seconds", seconds},
                       {"qpc_frequency", qint64(frequency.QuadPart)}, {"display_fps_status", "NOT_RUN"}};
    {
        QQuickWindow window;
        if (desktop)
            report.insert("case", "m1_a2_fixture");
        window.setTitle(desktop ? "miniRemote A2 — Space toggles feedback, Esc cancels"
                                : "miniRemote M0 D3D11 texture probe — Esc to stop");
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
        QTimer::singleShot(sample.live ? 30000 : (seconds + 5) * 1000, &window, &QCoreApplication::quit);
        window.showFullScreen();
        resize();
        const auto refresh = window.screen()->refreshRate();
        report.insert("screen_hz", refresh);
        sample.latest = sample.live && refresh > 0 && refresh < fps;
        app.exec();
    }

    if (sample.peer && sample.peer->state() != QProcess::NotRunning) {
        sample.peer->kill();
        sample.peer->waitForFinished(2000);
    }
    const auto &sequence = sample.sequence;
    if (replay) {
        report.insert("case", sample.live ? "m0_nvdec_live" : "m0_nvdec_texture");
        report.insert("source", sample.live ? "peer_connection" : "h264_annex_b");
        if (sample.live) {
            report.insert("peer_stats", sample.live->stats);
            report.insert("queue_peak", qint64(sample.live->peak));
            const auto firstTransfer = sample.transfers.isEmpty() ? 0 : sample.transfers.first().toInteger();
            const auto finalArrival = sample.live->arrivals.size() == replayFrameCount
                ? sample.live->arrivals.last().toInteger() : 0;
            report.insert("first_transfer_qpc", firstTransfer);
            report.insert("last_arrival_qpc", finalArrival);
            report.insert("decode_start_qpc", sample.decodeStarts);
            report.insert("transfer_qpc", sample.transfers);
            if (sample.latest) {
                report.insert("presentation_mode", "latest_per_render");
                report.insert("submitted_frame_ids", sample.submittedFrames);
                report.insert("superseded_frames", sample.transfers.size() - sample.submittedFrames.size());
            }
            const auto lastReceive = sample.live->stats.value("last_receive_qpc").toInteger();
            if (sample.completed && sample.error.isEmpty() && (sample.live->error || !firstTransfer
                || firstTransfer >= lastReceive || lastReceive > finalArrival))
                sample.error = "incomplete_live_overlap";
        }
        const int transferred = sample.live ? int(sample.transfers.size()) : sequence.currentFrame + 1;
        report.insert("transferred_frames", transferred);
        report.insert("rgba_gpu_copies", transferred);
        report.insert("decode_and_transfer_ms", 1000.0 * sample.transferTicks / frequency.QuadPart);
        if (sample.lastTransfer)
            report.insert("last_transfer_ms", 1000.0 * (sample.lastTransfer - sample.start) / frequency.QuadPart);
        const auto expectedSwaps = sample.latest ? size_t(sample.submittedFrames.size()) : size_t(replayFrameCount);
        if (sample.completed && sample.error.isEmpty() && (transferred != replayFrameCount
            || sequence.currentFrame != replayFrameCount - 1 || sequence.swaps.size() != expectedSwaps))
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
