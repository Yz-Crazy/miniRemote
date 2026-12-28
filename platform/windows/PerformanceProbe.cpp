#include "PerformanceProbe.h"

#include <QHash>
#include <QSettings>
#include <QtCore/qt_windows.h>
#include <dxgi1_2.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace remote {
namespace {

quint64 ticks(FILETIME t)
{
    return quint64(t.dwHighDateTime) << 32 | t.dwLowDateTime;
}

QJsonObject hardware(quint64 device, bool sending)
{
    QSettings cpu(R"(HKEY_LOCAL_MACHINE\HARDWARE\DESCRIPTION\System\CentralProcessor\0)", QSettings::NativeFormat);
    QJsonObject info{{"cpu", cpu.value("ProcessorNameString").toString().simplified().left(96)}};
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return info;
    for (UINT i = 0; ; ++i) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(factory->EnumAdapters1(i, &adapter)))
            break;
        if (FAILED(adapter->GetDesc1(&desc)) || desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            continue;
        const auto luid = quint64(quint32(desc.AdapterLuid.HighPart)) << 32 | desc.AdapterLuid.LowPart;
        if (device && device != luid)
            continue;
        info.insert("gpu", QString::fromWCharArray(desc.Description).left(96));
        info.insert("gpu_role", device ? "codec" : "primary");
        LARGE_INTEGER version{};
        if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version))) {
            info.insert("driver", QString("%1.%2.%3.%4").arg(HIWORD(version.HighPart)).arg(LOWORD(version.HighPart))
                        .arg(HIWORD(version.LowPart)).arg(LOWORD(version.LowPart)));
        }
        if (device) {
            if (desc.VendorId == 0x10de)
                info.insert("vendor_backend", sending ? "NVENC" : "NVDEC");
            else if (desc.VendorId == 0x1002)
                info.insert("vendor_backend", "AMF");
            else if (desc.VendorId == 0x8086)
                info.insert("vendor_backend", sending ? "QSV" : "oneVPL");
        }
        break;
    }
    return info;
}

} // namespace

struct PerformanceProbe::State {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER counter = nullptr;
    quint64 idle = 0, total = 0, device = 0;
    QJsonObject info;

    State()
    {
        if (PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS)
            PdhAddEnglishCounterW(query, LR"(\GPU Engine(*)\Utilization Percentage)", 0, &counter);
    }
    ~State()
    {
        if (query)
            PdhCloseQuery(query);
    }

    void gpuUsage(QJsonObject &result)
    {
        if (!counter || PdhCollectQueryData(query) != ERROR_SUCCESS)
            return;
        DWORD bytes = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bytes, &count, nullptr) != PDH_MORE_DATA ||
            bytes == 0 || bytes > 16 * 1024 * 1024)
            return;
        std::vector<BYTE> buffer(bytes);
        auto *items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(buffer.data());
        if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bytes, &count, items) != ERROR_SUCCESS)
            return;
        // Each engine has a counter per process. Sum those, then take the busiest engine.
        QHash<QString, double> engines;
        double peak = -1;
        for (DWORD i = 0; i < count; ++i) {
            const auto &value = items[i].FmtValue;
            if ((value.CStatus != PDH_CSTATUS_VALID_DATA && value.CStatus != PDH_CSTATUS_NEW_DATA) ||
                !std::isfinite(value.doubleValue) || value.doubleValue < 0)
                continue;
            const auto name = QString::fromWCharArray(items[i].szName);
            const auto pos = name.indexOf("_luid_");
            if (pos < 0)
                continue;
            auto &sum = engines[name.mid(pos)];
            sum += value.doubleValue;
            peak = std::max(peak, sum);
        }
        if (peak >= 0)
            result.insert("gpu_percent", std::min(100., peak));
    }
};

PerformanceProbe::PerformanceProbe() = default;
PerformanceProbe::~PerformanceProbe() = default;

QJsonObject PerformanceProbe::sample(quint64 device, bool sending)
{
    if (!state_)
        state_ = std::make_unique<State>();
    auto &s = *state_;
    if (s.info.isEmpty() || s.device != device) {
        s.info = hardware(device, sending);
        s.device = device;
    }
    auto result = s.info;
    FILETIME idle, kernel, user;
    if (GetSystemTimes(&idle, &kernel, &user)) {
        const auto total = ticks(kernel) + ticks(user);
        if (s.total && total > s.total && ticks(idle) >= s.idle && ticks(idle) - s.idle <= total - s.total)
            result.insert("cpu_percent", 100. * (1. - double(ticks(idle) - s.idle) / double(total - s.total)));
        s.total = total;
        s.idle = ticks(idle);
    }
    s.gpuUsage(result);
    return result;
}

} // namespace remote
