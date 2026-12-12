// Read-only bridge to Arma 3's official graphics extension exports.
// No hooks, DirectX calls, COM references, or graphics locks are acquired here.

#include "engine_graphics.hpp"

#include <Windows.h>

namespace zulufx::graphics::engine
{
namespace
{
    struct RVExtensionRenderInfo
    {
        ID3D11Device *d3dDevice;
        ID3D11DeviceContext *d3dDeviceContext;
    };

    const char *flag(bool value) noexcept
    {
        return value ? "1" : "0";
    }
}

Snapshot snapshot() noexcept
{
    Snapshot result;

    HMODULE executable = GetModuleHandleW(nullptr);
    if (executable == nullptr)
        return result;

    // RVExtensionGData is an exported DATA SYMBOL containing a pointer
    // to the current render info, rather than a callable function.
    const FARPROC data_symbol = GetProcAddress(executable, "RVExtensionGData");
    result.data_export = data_symbol != nullptr;
    result.lock_export = GetProcAddress(executable, "RVExtensionGLock") != nullptr;
    result.reset_export =
        GetProcAddress(executable, "RVExtensionGSetResetHook") != nullptr;

    if (data_symbol == nullptr)
        return result;

    const auto *data_slot =
        reinterpret_cast<const RVExtensionRenderInfo *const *>(data_symbol);
    const RVExtensionRenderInfo *info = *data_slot;
    if (info == nullptr)
        return result;

    // Borrowed addresses only: do not AddRef, release, or call any methods.
    result.device = info->d3dDevice;
    result.context = info->d3dDeviceContext;
    return result;
}

std::string status(const Snapshot &state, const ID3D11Device *observed_device)
{
    // A pointer match is useful for validating discovery, but a mismatch
    // can also occur when the engine or another graphics add-on uses a COM wrapper.
    const char *same_pointer = "na";
    if (observed_device != nullptr && state.device != nullptr)
        same_pointer = observed_device == state.device ? "1" : "0";

    return std::string("engineData=") + flag(state.data_export) +
        ";device=" + flag(state.device != nullptr) +
        ";context=" + flag(state.context != nullptr) +
        ";lock=" + flag(state.lock_export) +
        ";reset=" + flag(state.reset_export) +
        ";observerDevice=" + flag(observed_device != nullptr) +
        ";samePointer=" + same_pointer;
}
}
