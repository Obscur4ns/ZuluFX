// ZuluFX DirectX 11 observer: opt-in Present and PSSetShader diagnostics.
// The hooks only count calls and forward all arguments unchanged.

#include "dxgi_observer.hpp"
#include "shader_sampling.hpp"
#include "shader_identity.hpp"
#include "engine_pipeline.hpp"

#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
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
    using PSSetShaderFunction = void(STDMETHODCALLTYPE *)(
        ID3D11DeviceContext *, ID3D11PixelShader *,
        ID3D11ClassInstance *const *, UINT);
    using CreatePixelShaderFunction = HRESULT(STDMETHODCALLTYPE *)(
        ID3D11Device *, const void *, SIZE_T,
        ID3D11ClassLinkage *, ID3D11PixelShader **);

    std::mutex g_control_mutex;
    std::atomic<std::uint64_t> g_present_calls{0};
    std::atomic<std::uint64_t> g_ps_bind_calls{0};
    std::atomic<std::uint64_t> g_ps_null_calls{0};
    std::atomic<std::uint64_t> g_game_create_calls{0};
    std::atomic<std::uint32_t> g_in_flight{0};

    PresentFunction g_original_present = nullptr;
    PSSetShaderFunction g_original_ps_set_shader = nullptr;
    CreatePixelShaderFunction g_original_create_pixel_shader = nullptr;
    CreatePixelShaderFunction g_original_game_create_pixel_shader = nullptr;
    void *g_present_target = nullptr;
    void *g_ps_target = nullptr;
    void *g_create_target = nullptr;
    void *g_game_create_target = nullptr;
    bool g_observing = false;

    class InFlightCall
    {
    public:
        InFlightCall() noexcept
        {
            g_in_flight.fetch_add(1, std::memory_order_acq_rel);
        }

        ~InFlightCall()
        {
            g_in_flight.fetch_sub(1, std::memory_order_acq_rel);
        }
    };

    HRESULT STDMETHODCALLTYPE observed_present(
        IDXGISwapChain *chain, UINT sync_interval, UINT flags)
    {
        InFlightCall guard;
        g_present_calls.fetch_add(1, std::memory_order_relaxed);
        sampling::record_present();
        pipeline::record_present();
        return g_original_present(chain, sync_interval, flags);
    }

    void STDMETHODCALLTYPE observed_ps_set_shader(
        ID3D11DeviceContext *context, ID3D11PixelShader *shader,
        ID3D11ClassInstance *const *class_instances, UINT class_count)
    {
        InFlightCall guard;
        g_ps_bind_calls.fetch_add(1, std::memory_order_relaxed);
        if (shader == nullptr)
            g_ps_null_calls.fetch_add(1, std::memory_order_relaxed);
        sampling::record_shader(shader);
        pipeline::record_shader_binding(context, shader);

        g_original_ps_set_shader(context, shader, class_instances, class_count);
    }

    HRESULT STDMETHODCALLTYPE observed_create_pixel_shader(
        ID3D11Device *device, const void *bytecode, SIZE_T bytecode_length,
        ID3D11ClassLinkage *linkage, ID3D11PixelShader **shader_out)
    {
        InFlightCall guard;
        const HRESULT result = g_original_create_pixel_shader(
            device, bytecode, bytecode_length, linkage, shader_out);

        if (SUCCEEDED(result) && shader_out != nullptr && *shader_out != nullptr)
        {
            identity::record_created(bytecode, bytecode_length, *shader_out);
            sampling::record_created_shader(*shader_out);
        }

        return result;
    }

    HRESULT STDMETHODCALLTYPE observed_game_create_pixel_shader(
        ID3D11Device *device, const void *bytecode, SIZE_T bytecode_length,
        ID3D11ClassLinkage *linkage, ID3D11PixelShader **shader_out)
    {
        InFlightCall guard;
        g_game_create_calls.fetch_add(1, std::memory_order_relaxed);
        const HRESULT result = g_original_game_create_pixel_shader(
            device, bytecode, bytecode_length, linkage, shader_out);

        if (SUCCEEDED(result) && shader_out != nullptr && *shader_out != nullptr)
        {
            identity::record_created(bytecode, bytecode_length, *shader_out);
            sampling::record_created_shader(*shader_out);
        }

        return result;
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

    // Query the COM vtables of a temporary D3D11 device and immediate context.
    // These addresses are only candidates for the game's actual DXGI/D3D11 paths.
    std::string find_hook_addresses(
        void *&present_address, void *&ps_address, void *&create_address)
    {
        present_address = nullptr;
        ps_address = nullptr;
        create_address = nullptr;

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

        if (SUCCEEDED(hr))
        {
            if (swap_chain != nullptr)
            {
                // IDXGISwapChain::Present is slot 8.
                void **vtable = *reinterpret_cast<void ***>(swap_chain);
                present_address = vtable[8];
            }
            if (device != nullptr)
            {
                // ID3D11Device::CreatePixelShader is slot 15.
                void **vtable = *reinterpret_cast<void ***>(device);
                create_address = vtable[15];
            }
            if (context != nullptr)
            {
                // ID3D11DeviceContext::PSSetShader is slot 9.
                void **vtable = *reinterpret_cast<void ***>(context);
                ps_address = vtable[9];
            }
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
        if (present_address == nullptr || ps_address == nullptr ||
            create_address == nullptr)
            return "error:probe-hook-address";

        return {};
    }

    void reset_hook_state()
    {
        g_present_target = nullptr;
        g_ps_target = nullptr;
        g_create_target = nullptr;
        g_game_create_target = nullptr;
        g_original_game_create_pixel_shader = nullptr;
        g_original_present = nullptr;
        g_original_ps_set_shader = nullptr;
        g_original_create_pixel_shader = nullptr;
        g_observing = false;
    }

}

std::string start_observer()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);

    if (g_observing)
        return "observer=active";

    if (g_present_target != nullptr || g_ps_target != nullptr ||
        g_create_target != nullptr || g_game_create_target != nullptr)
        return "error:observer-needs-cleanup";

    void *present_address = nullptr;
    void *ps_address = nullptr;
    void *create_address = nullptr;
    const std::string probe_error =
        find_hook_addresses(present_address, ps_address, create_address);
    if (!probe_error.empty())
        return probe_error;

    MH_STATUS result = MH_Initialize();
    if (result != MH_OK)
        return minhook_error("minhook-init", result);

    void *present_trampoline = nullptr;
    result = MH_CreateHook(present_address,
        reinterpret_cast<void *>(&observed_present), &present_trampoline);
    if (result != MH_OK)
    {
        MH_Uninitialize();
        return minhook_error("create-present-hook", result);
    }

    g_present_target = present_address;
    g_original_present = reinterpret_cast<PresentFunction>(present_trampoline);

    void *ps_trampoline = nullptr;
    result = MH_CreateHook(ps_address,
        reinterpret_cast<void *>(&observed_ps_set_shader), &ps_trampoline);
    if (result != MH_OK)
    {
        MH_RemoveHook(g_present_target);
        MH_Uninitialize();
        reset_hook_state();
        return minhook_error("create-ps-hook", result);
    }

    g_ps_target = ps_address;
    g_original_ps_set_shader = reinterpret_cast<PSSetShaderFunction>(ps_trampoline);

    void *create_trampoline = nullptr;
    result = MH_CreateHook(create_address,
        reinterpret_cast<void *>(&observed_create_pixel_shader), &create_trampoline);
    if (result != MH_OK)
    {
        MH_RemoveHook(g_ps_target);
        MH_RemoveHook(g_present_target);
        MH_Uninitialize();
        reset_hook_state();
        return minhook_error("create-shader-hook", result);
    }

    g_create_target = create_address;
    g_original_create_pixel_shader =
        reinterpret_cast<CreatePixelShaderFunction>(create_trampoline);

    // A process-wide hook must never remain patched after its DLL unloads.
    HMODULE pinned_module = nullptr;
    constexpr DWORD pin_flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                 GET_MODULE_HANDLE_EX_FLAG_PIN;
    if (!GetModuleHandleExW(pin_flags,
        reinterpret_cast<LPCWSTR>(&observed_present), &pinned_module))
    {
        MH_RemoveHook(g_create_target);
        MH_RemoveHook(g_ps_target);
        MH_RemoveHook(g_present_target);
        MH_Uninitialize();
        reset_hook_state();
        return "error:pin-module";
    }

    g_present_calls.store(0, std::memory_order_relaxed);
    g_ps_bind_calls.store(0, std::memory_order_relaxed);
    g_ps_null_calls.store(0, std::memory_order_relaxed);
    g_game_create_calls.store(0, std::memory_order_relaxed);
    sampling::reset();
    identity::reset();

    result = MH_EnableHook(MH_ALL_HOOKS);
    if (result != MH_OK)
    {
        MH_DisableHook(MH_ALL_HOOKS);
        MH_RemoveHook(g_create_target);
        MH_RemoveHook(g_ps_target);
        MH_RemoveHook(g_present_target);
        MH_Uninitialize();
        reset_hook_state();
        return minhook_error("enable-hooks", result);
    }

    g_observing = true;
    return "observer=active";
}

std::string stop_observer()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);

    if (g_present_target == nullptr && g_ps_target == nullptr &&
        g_create_target == nullptr && g_game_create_target == nullptr)
        return "observer=stopped";

    const MH_STATUS disabled = MH_DisableHook(MH_ALL_HOOKS);
    if (disabled != MH_OK && disabled != MH_ERROR_DISABLED)
        return minhook_error("disable-hooks", disabled);

    g_observing = false;
    sampling::set_mode("pause");

    // Wait for callbacks that had entered the hooks before disabling them.
    // If they do not drain, retain the trampolines instead of freeing live code.
    const ULONGLONG start = GetTickCount64();
    while (g_in_flight.load(std::memory_order_acquire) != 0 ||
           pipeline::has_in_flight())
    {
        if (GetTickCount64() - start >= 2000)
            return "error:observer-drain-timeout";
        Sleep(1);
    }

    const std::string pipeline_error = pipeline::after_disable();
    if (!pipeline_error.empty())
        return pipeline_error;

    if (g_game_create_target != nullptr)
    {
        const MH_STATUS removed = MH_RemoveHook(g_game_create_target);
        if (removed != MH_OK)
            return minhook_error("remove-game-create-hook", removed);
        g_game_create_target = nullptr;
        g_original_game_create_pixel_shader = nullptr;
    }

    if (g_create_target != nullptr)
    {
        const MH_STATUS removed = MH_RemoveHook(g_create_target);
        if (removed != MH_OK)
            return minhook_error("remove-create-hook", removed);
        g_create_target = nullptr;
    }

    if (g_ps_target != nullptr)
    {
        const MH_STATUS removed = MH_RemoveHook(g_ps_target);
        if (removed != MH_OK)
            return minhook_error("remove-ps-hook", removed);
        g_ps_target = nullptr;
    }

    if (g_present_target != nullptr)
    {
        const MH_STATUS removed = MH_RemoveHook(g_present_target);
        if (removed != MH_OK)
            return minhook_error("remove-present-hook", removed);
        g_present_target = nullptr;
    }

    const MH_STATUS uninitialized = MH_Uninitialize();
    if (uninitialized != MH_OK)
        return minhook_error("minhook-uninit", uninitialized);

    sampling::release_game_device();
    reset_hook_state();
    return "observer=stopped";
}

std::string attach_engine_pipeline()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    if (!g_observing)
        return "error:observer-not-active";
    return pipeline::attach();
}

std::string engine_pipeline_status()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return pipeline::status();
}

std::string pipeline_sample_control(const char *mode)
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    if (!g_observing)
        return "error:observer-not-active";
    return pipeline::sample_control(mode);
}

std::string pipeline_sample_status()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return pipeline::sample_status();
}

std::string pipeline_sample_compare()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return pipeline::sample_compare();
}

std::string pipeline_pass_status()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return pipeline::pass_status();
}

std::string pipeline_pass_compare()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return pipeline::pass_compare();
}

std::string pipeline_pass_targets()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return pipeline::pass_target_info();
}

std::string pipeline_probe_arm(unsigned rank)
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    if (!g_observing)
        return "error:observer-not-active";
    return pipeline::arm_pass_probe(rank);
}

std::string pipeline_probe_status()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return pipeline::pass_probe_status();
}

std::string pipeline_probe_off()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return pipeline::stop_pass_probe();
}

std::string observer_status()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);

    return std::string("observer=") + (g_observing ? "active" : "stopped") +
        ";present=" + std::to_string(g_present_calls.load(std::memory_order_relaxed)) +
        ";psbind=" + std::to_string(g_ps_bind_calls.load(std::memory_order_relaxed)) +
        ";psnull=" + std::to_string(g_ps_null_calls.load(std::memory_order_relaxed)) +
        ";gameHook=" + std::to_string(g_game_create_target != nullptr ? 1 : 0) +
        ";gameCreates=" + std::to_string(g_game_create_calls.load(std::memory_order_relaxed));
}

std::string attach_game_creation()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    if (!g_observing)
        return "error:observer-not-active";
    if (g_game_create_target != nullptr)
        return "game-hook=active";

    const auto address = sampling::game_create_entry();
    if (address == 0)
        return "error:game-device-not-seen";

    void *target = reinterpret_cast<void *>(address);
    if (target == g_create_target)
        return "game-hook=already-covered";
    if (target == g_ps_target || target == g_present_target)
        return "error:unexpected-game-hook-address";

    // For this first experiment, only hook Microsoft's d3d11.dll path.
    // Decline unexpected wrappers until they've been investigated separately.
    HMODULE target_module = nullptr;
    constexpr DWORD module_flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    if (!GetModuleHandleExW(module_flags,
        reinterpret_cast<LPCWSTR>(target), &target_module) ||
        target_module == nullptr || target_module != GetModuleHandleW(L"d3d11.dll"))
        return "error:game-target-not-d3d11";

    void *trampoline = nullptr;
    MH_STATUS result = MH_CreateHook(target,
        reinterpret_cast<void *>(&observed_game_create_pixel_shader),
        &trampoline);
    if (result != MH_OK)
        return minhook_error("create-game-hook", result);

    g_original_game_create_pixel_shader =
        reinterpret_cast<CreatePixelShaderFunction>(trampoline);
    g_game_create_calls.store(0, std::memory_order_relaxed);

    result = MH_EnableHook(target);
    if (result != MH_OK)
    {
        const MH_STATUS removed = MH_RemoveHook(target);
        if (removed != MH_OK)
        {
            // Retain the target/trampoline for observer-stop cleanup.
            g_game_create_target = target;
            return minhook_error("remove-failed-game-hook", removed);
        }
        g_original_game_create_pixel_shader = nullptr;
        return minhook_error("enable-game-hook", result);
    }

    g_game_create_target = target;
    return "game-hook=active";
}

std::string sample_control(const char *mode)
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    if (!g_observing)
        return "error:observer-not-active";
    return sampling::set_mode(mode);
}

std::string sample_status()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return sampling::status();
}

std::string sample_compare()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return sampling::compare();
}

std::string shader_status()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return identity::status();
}

std::string shader_coverage()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return sampling::coverage();
}

std::string shader_devices()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return sampling::device_coverage();
}

std::string shader_routes()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    if (!g_observing)
        return "error:observer-not-active";
    return sampling::shader_routes(reinterpret_cast<std::uintptr_t>(g_create_target));
}

std::string shader_modules()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    if (!g_observing)
        return "error:observer-not-active";
    return sampling::shader_modules(reinterpret_cast<std::uintptr_t>(g_create_target));
}

std::string sample_coverage()
{
    std::lock_guard<std::mutex> lock(g_control_mutex);
    return sampling::sample_coverage();
}

std::string probe_shader_creation(bool on_game_device)
{
    std::lock_guard<std::mutex> lock(g_control_mutex);

    if (!g_observing)
        return "error:observer-not-active";
    if (on_game_device && g_game_create_target == nullptr)
        return "error:game-hook-not-active";

    // Load the shader compiler only for this explicit diagnostic command.
    // Normal extension loading does not depend on D3DCompiler_47.
    HMODULE compiler_module = LoadLibraryW(L"d3dcompiler_47.dll");
    if (compiler_module == nullptr)
        return "error:compiler-not-found";

    using CompileFunction = HRESULT(WINAPI *)(
        LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *,
        LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);

    const auto compile = reinterpret_cast<CompileFunction>(
        GetProcAddress(compiler_module, "D3DCompile"));

    if (compile == nullptr)
    {
        FreeLibrary(compiler_module);
        return "error:compiler-export-not-found";
    }

    static constexpr char kProbeSource[] =
        "float4 main() : SV_Target { return float4(0.125,0.25,0.5,1); }";

    ID3DBlob *compiled = nullptr;
    ID3DBlob *errors = nullptr;
    const HRESULT compiled_result = compile(
        kProbeSource, sizeof(kProbeSource) - 1, "ZuluFXProbe", nullptr,
        nullptr, "main", "ps_5_0", 0, 0, &compiled, &errors);

    if (errors != nullptr)
        errors->Release();

    if (FAILED(compiled_result) || compiled == nullptr)
    {
        if (compiled != nullptr)
            compiled->Release();
        FreeLibrary(compiler_module);
        return "error:probe-compile";
    }

    ID3D11Device *device = nullptr;
    if (on_game_device)
    {
        device = sampling::borrowed_game_device();
        if (device == nullptr)
        {
            compiled->Release();
            FreeLibrary(compiler_module);
            return "error:game-device-not-seen";
        }

        // The SQF command runs on a different thread than the renderer.
        // Don't call into a device explicitly created as single-threaded.
        if ((device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) != 0)
        {
            compiled->Release();
            FreeLibrary(compiler_module);
            return "error:game-device-single-threaded";
        }
        device->AddRef();
    }
    else
    {
        const HRESULT device_result = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
            nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);

        if (FAILED(device_result) || device == nullptr)
        {
            compiled->Release();
            FreeLibrary(compiler_module);
            return "error:probe-device";
        }
    }

    const auto game_before = g_game_create_calls.load(std::memory_order_relaxed);
    ID3D11PixelShader *shader = nullptr;
    const HRESULT shader_result = device->CreatePixelShader(
        compiled->GetBufferPointer(), compiled->GetBufferSize(), nullptr, &shader);

    compiled->Release();
    FreeLibrary(compiler_module);

    if (FAILED(shader_result) || shader == nullptr)
    {
        if (shader != nullptr)
            shader->Release();
        device->Release();
        return "error:probe-create-shader";
    }

    // Only the CreatePixelShader hook may populate the identity table.
    const bool intercepted = identity::hash_for(shader) != 0;

    // The temporary shader is never bound or drawn. Forget its identity
    // before releasing it so pointer reuse cannot produce false matches.
    identity::forget(shader);
    shader->Release();
    device->Release();

    if (on_game_device)
    {
        const bool game_hook_ran =
            g_game_create_calls.load(std::memory_order_relaxed) > game_before;
        return std::string("gameProbe=ok;hooked=") + (game_hook_ran ? "1" : "0") +
            ";hashed=" + (intercepted ? "1" : "0");
    }

    return intercepted ? "probe=ok;hooked=1" : "probe=ok;hooked=0";
}

}
