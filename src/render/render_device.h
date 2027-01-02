#pragma once

#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <memory>
#include <vector>

namespace still {
// Shared only within a rendering thread. Contexts, presentation and recovery are window-local.
struct RenderDevice {
    LUID adapter{};
    bool software = false;
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    Microsoft::WRL::ComPtr<ID3D11Device> d3d;
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
    Microsoft::WRL::ComPtr<ID2D1Device> d2d;
};

class RenderDevicePool {
public:
    HRESULT acquire(HMONITOR monitor, bool software, std::shared_ptr<RenderDevice>& result);

private:
    std::vector<std::weak_ptr<RenderDevice>> devices_;
};
}
