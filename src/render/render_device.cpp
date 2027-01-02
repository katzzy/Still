#include "render_device.h"

#include <algorithm>
#include <vector>

namespace still {
using Microsoft::WRL::ComPtr;

namespace {
HRESULT selectAdapter(IDXGIFactory4* factory, HMONITOR monitor, bool software, IDXGIAdapter1** result) {
    if (software) return factory->EnumWarpAdapter(IID_PPV_ARGS(result));
    ComPtr<IDXGIAdapter1> primary;
    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        const auto hr = factory->EnumAdapters1(index, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(hr)) return hr;
        DXGI_ADAPTER_DESC1 info{};
        if (FAILED(adapter->GetDesc1(&info)) || (info.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        if (!primary) primary = adapter;
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIOutput> output;
            if (FAILED(adapter->EnumOutputs(i, &output))) break;
            DXGI_OUTPUT_DESC desc{};
            if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor)
                return adapter.CopyTo(result);
        }
    }
    return primary ? primary.CopyTo(result) : DXGI_ERROR_NOT_FOUND;
}
}

HRESULT RenderDevice::acquire(HMONITOR monitor, bool software, std::shared_ptr<RenderDevice>& result) {
    static thread_local std::vector<std::weak_ptr<RenderDevice>> devices;
    ComPtr<IDXGIFactory4> factory;
    std::erase_if(devices, [&](const auto& weak) {
        const auto device = weak.lock();
        if (!device || !device->factory->IsCurrent() || FAILED(device->d3d->GetDeviceRemovedReason())) return true;
        factory = device->factory;
        return false;
    });
    HRESULT hr;
    if (!factory && FAILED(hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) return hr;
    ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 info{};
    if (FAILED(hr = selectAdapter(factory.Get(), monitor, software, &adapter)) ||
        FAILED(hr = adapter->GetDesc1(&info))) return hr;
    for (const auto& weak : devices) {
        if (auto device = weak.lock(); device && device->software == software &&
            device->adapter.LowPart == info.AdapterLuid.LowPart && device->adapter.HighPart == info.AdapterLuid.HighPart) {
            result = std::move(device);
            return S_OK;
        }
    }

    auto device = std::make_shared<RenderDevice>();
    device->factory = std::move(factory);
    device->adapter = info.AdapterLuid;
    device->software = software;
    ComPtr<ID2D1Factory1> d2dFactory;
    if (FAILED(hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                       nullptr, 0, D3D11_SDK_VERSION, &device->d3d, nullptr, nullptr)) ||
        FAILED(hr = device->d3d.As(&device->dxgi)) ||
        FAILED(hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory.GetAddressOf())) ||
        FAILED(hr = d2dFactory->CreateDevice(device->dxgi.Get(), &device->d2d))) return hr;
    devices.emplace_back(device);
    result = std::move(device);
    return S_OK;
}
}
