// ZuluFX DXGI observer: opt-in, read-only Present hook for local testing.
// No rendering, resource mutation, or shader interception happens here.

#include "dxgi_observer.hpp"

#include <Windows.h>
#include <d3d11.h>
#include <MinHook.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

namespace zulufx::graphics
{
namespace
{
    using PresentFunction = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, UINT, UINT);

    std::mutex g_control_mutex;
    std::atomic<std::uint64_t> g_present_calls{0};
    PresentFunction g_original_present = nullptr;
    void *g_present_target = nullptr;
    bool g_observing = false;

    HRESULT STDMETHODCALLTYPE observed_present(
        IDXGISwapChain *chain, UINT sync_interval, UINT flags)
    {
        g_present_calls.fetch_add(1, std::memory_order_relaxed);
        return g_original_present(chain, sync_interval, flags);
    }

    std::string minhook_error(const char *operation, MH_STATUS status)
    {
        return std::string("error:") + operation + ":" + MH_StatusToString(status);
    }

    std::string hresult_error(HRESULT hr)
    {
        char buffer[48] = {};
        std::snprintf(buffer, sizeof(buffer), "error:probe-device:0x%08X",
            static_cast<unsigned int>(hr));
        return buffer;
    }

    // Obtain the process-wide DXGI Present method address from a temporary,
    // hidden D3D11 swap chain; the probe's resources are then released.
    std::string find_present_address(void *&address)
    {
        address = nullptr;

        constexpr wchar_t kWindowClass[] = L"ZuluFX_DXGI_ProbeWindow";
        WNDCLASSW wc = {};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kWindowClass;

        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return "error:probe-register-window";

        HWND window = CreateWindowExW(0, kWindowClass, L"ZuluFX DXGI probe",
            WS_OVERLAPPEDWINDOW, 0, 0, 2, 2,
            nullptr, nullptr, wc.hInstance, nullptr);

        if (window == nullptr)
            return "error:probe-create-window";

        DXGI_SWAP_CHAIN_DESC desc = {};
        desc.BufferDesc.Width = 2;
        desc.BufferDesc.Height = 2;
        desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BufferDesc.RefreshRate.Numerator = 60;
        desc.BufferDesc.RefreshRate.Denominator = 1;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 1;
        desc.OutputWindow = window;
        desc.Windowed = TRUE;
        desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

        IDXGISwapChain *swap_chain = nullptr;
        ID3D11Device *device = nullptr;
        ID3D11DeviceContext *context = nullptr;

        const HRESULT hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
            nullptr, 0, D3D11_SDK_VERSION, &desc,
            &swap_chain, &device, nullptr, &context);

        if (SUCCEEDED(hr) && swap_chain != nullptr)
        {
            // IDXGISwapChain inherits 8 COM methods; Present occupies slot 8.
            void **vtable = *reinterpret_cast<void ***>(swap_chain);
            address = vtable[8];
        }

        if (context != nullptr)
            context->Release();
        if (swap_chain != nullptr)
            swap_chain->Release();
        if (device != nullptr)
            device->Release();

        DestroyWindow(window);

        if (FAILED(hr))
            return hresult_error(hr);
        if (address == nullptr)
            return "error:probe-present-address";

        return {};
    }

    void reset_hook_state()
    {
        g_present_target = nullptr;
        g_original_present = nullptr;
        g_observing = false;
    }
}

std::string start_observer()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);

    if (g_observing)
        return "observer=active";

    if (g_present_target != nullptr)
        return "error:observer-needs-cleanup";

    void *address = nullptr;
    const std::string probe_error = find_present_address(address);
    if (!probe_error.empty())
        return probe_error;

    MH_STATUS result = MH_Initialize();
    if (result != MH_OK)
        return minhook_error("minhook-init", result);

    void *trampoline = nullptr;
    result = MH_CreateHook(address, reinterpret_cast<void *>(&observed_present), &trampoline);
    if (result != MH_OK)
    {
        MH_Uninitialize();
        return minhook_error("create-hook", result);
    }

    g_present_target = address;
    g_original_present = reinterpret_cast<PresentFunction>(trampoline);

    // Keep the extension resident after installing a process-wide hook.
    // The hook is disabled explicitly with observer-stop or at process exit.
    HMODULE pinned_module = nullptr;
    const DWORD pin_flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_PIN;
    if (!GetModuleHandleExW(pin_flags,
        reinterpret_cast<LPCWSTR>(&observed_present), &pinned_module))
    {
        MH_RemoveHook(g_present_target);
        MH_Uninitialize();
        reset_hook_state();
        return "error:pin-module";
    }

    g_present_calls.store(0, std::memory_order_relaxed);
    result = MH_EnableHook(g_present_target);
    if (result != MH_OK)
    {
        MH_RemoveHook(g_present_target);
        MH_Uninitialize();
        reset_hook_state();
        return minhook_error("enable-hook", result);
    }

    g_observing = true;
    return "observer=active";
}

std::string stop_observer()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);

    if (g_present_target == nullptr)
        return "observer=stopped";

    const MH_STATUS disabled = MH_DisableHook(g_present_target);
    if (disabled != MH_OK && disabled != MH_ERROR_DISABLED)
        return minhook_error("disable-hook", disabled);

    g_observing = false;
    const MH_STATUS removed = MH_RemoveHook(g_present_target);
    if (removed != MH_OK)
        return minhook_error("remove-hook", removed);

    MH_Uninitialize();
    reset_hook_state();
    return "observer=stopped";
}

std::string observer_status()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);

    return std::string("observer=") + (g_observing ? "active" : "stopped") +
        ";present=" + std::to_string(g_present_calls.load(std::memory_order_relaxed));
}
}
