// Bridge to Arma 3's official graphics extension exports.
// Identity checks acquire ArmA's graphics lock before invoking COM methods.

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

namespace
{
    struct GraphicsLockGuard
    {
        virtual void ReleaseLock() const = 0;
        virtual ~GraphicsLockGuard() = default;
    };

    using GraphicsLock = GraphicsLockGuard *(__stdcall *)();

    struct ScopedGraphicsLock
    {
        GraphicsLockGuard *guard;
        ~ScopedGraphicsLock()
        {
            if (guard != nullptr)
                guard->ReleaseLock();
        }
    };

    const char *compare_identity(IUnknown *a, IUnknown *b) noexcept
    {
        if (a == nullptr || b == nullptr)
            return "na";
        return a == b ? "1" : "0";
    }

    IUnknown *identity(IUnknown *object) noexcept
    {
        if (object == nullptr)
            return nullptr;

        IUnknown *result = nullptr;
        if (FAILED(object->QueryInterface(__uuidof(IUnknown),
                reinterpret_cast<void **>(&result))))
            return nullptr;
        return result;
    }
}

std::string identity_status(const ID3D11Device *observed_device)
{
    HMODULE executable = GetModuleHandleW(nullptr);
    if (executable == nullptr)
        return "engineIdentity=no-executable";

    auto acquire = reinterpret_cast<GraphicsLock>(
        GetProcAddress(executable, "RVExtensionGLock"));
    if (acquire == nullptr)
        return "engineIdentity=no-lock-export";

    ScopedGraphicsLock lock{acquire()};
    if (lock.guard == nullptr)
        return "engineIdentity=lock-unavailable";

    const Snapshot state = snapshot();
    if (state.device == nullptr || state.context == nullptr)
        return "engineIdentity=no-engine-device";

    ID3D11Device *context_device = nullptr;
    const_cast<ID3D11DeviceContext *>(state.context)->GetDevice(&context_device);
    const bool has_context_device = context_device != nullptr;

    IUnknown *engine_id = identity(const_cast<ID3D11Device *>(state.device));
    IUnknown *context_id = identity(context_device);
    IUnknown *observer_id = identity(const_cast<ID3D11Device *>(observed_device));

    const char *context_same = compare_identity(engine_id, context_id);
    const char *observer_same = compare_identity(engine_id, observer_id);

    if (observer_id != nullptr)
        observer_id->Release();
    if (context_id != nullptr)
        context_id->Release();
    if (engine_id != nullptr)
        engine_id->Release();
    if (context_device != nullptr)
        context_device->Release();

    return std::string("engineIdentity=ok;ctxDevice=") +
        flag(has_context_device) +
        ";ctxComSame=" + context_same +
        ";observerComSame=" + observer_same;
}
}
