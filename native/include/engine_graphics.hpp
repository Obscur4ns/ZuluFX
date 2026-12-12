#pragma once

#include <d3d11.h>
#include <string>

namespace zulufx::graphics::engine
{
    // Non-owning snapshot of Arma 3's exported graphics interface.
    // These pointers are for identification only. Never issue D3D calls
    // using them without acquiring the engine's RVExtensionGLock first.
    // Never retain these pointers across renderer reset or shutdown.
    struct Snapshot
    {
        bool data_export = false;
        bool lock_export = false;
        bool reset_export = false;
        const ID3D11Device *device = nullptr;
        const ID3D11DeviceContext *context = nullptr;
    };

    Snapshot snapshot() noexcept;
    std::string status(const Snapshot &state, const ID3D11Device *observed_device);
    std::string identity_status(const ID3D11Device *observed_device);
}
