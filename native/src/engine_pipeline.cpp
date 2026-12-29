// Optional read-only draw/target observation on Arma's exported D3D11 context.
// This is a diagnostic bootstrap for the future ZuluFX render-pass classifier.

#include "engine_pipeline.hpp"
#include "engine_graphics.hpp"
#include "pipeline_capture.hpp"

#include <Windows.h>
#include <d3d11.h>
#include <MinHook.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cwchar>
#include <string>

namespace zulufx::graphics::pipeline
{
namespace
{
    using OMSetRenderTargetsFunction = void(STDMETHODCALLTYPE *)(
        ID3D11DeviceContext *, UINT, ID3D11RenderTargetView *const *,
        ID3D11DepthStencilView *);
    using DrawFunction = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, UINT, UINT);
    using DrawIndexedFunction = void(STDMETHODCALLTYPE *)(
        ID3D11DeviceContext *, UINT, UINT, INT);

    struct GraphicsLockGuard
    {
        virtual void ReleaseLock() const = 0;
        virtual ~GraphicsLockGuard() = default;
    };

    using GraphicsLock = GraphicsLockGuard *(__stdcall *)();

    struct ScopedGraphicsLock
    {
        GraphicsLockGuard *guard = nullptr;
        ~ScopedGraphicsLock()
        {
            if (guard != nullptr)
                guard->ReleaseLock();
        }
    };

    std::array<void *, 3> g_targets{};
    OMSetRenderTargetsFunction g_original_targets = nullptr;
    DrawFunction g_original_draw = nullptr;
    DrawIndexedFunction g_original_indexed = nullptr;
    std::atomic<std::uintptr_t> g_context{0};
    std::atomic<std::uintptr_t> g_current_target{0};
    std::atomic<std::uintptr_t> g_current_shader{0};
    std::atomic<std::uint64_t> g_ps_binds{0};
    std::atomic<std::uint32_t> g_in_flight{0};
    std::atomic<std::uint64_t> g_rt_sets{0};
    std::atomic<std::uint64_t> g_rt_non_null{0};
    std::atomic<std::uint64_t> g_draw_calls{0};
    std::atomic<std::uint64_t> g_indexed_calls{0};
    std::atomic<std::uint64_t> g_draw_without_rt{0};
    bool g_active = false;
    std::string g_route;

    struct CallbackGuard
    {
        CallbackGuard() noexcept
        {
            g_in_flight.fetch_add(1, std::memory_order_acq_rel);
        }
        ~CallbackGuard()
        {
            g_in_flight.fetch_sub(1, std::memory_order_acq_rel);
        }
    };

    bool is_engine_context(ID3D11DeviceContext *context) noexcept
    {
        return reinterpret_cast<std::uintptr_t>(context) ==
            g_context.load(std::memory_order_acquire);
    }

    void record_draw(ID3D11DeviceContext *context, bool indexed, UINT elements) noexcept
    {
        if (!is_engine_context(context))
            return;

        if (indexed)
            g_indexed_calls.fetch_add(1, std::memory_order_relaxed);
        else
            g_draw_calls.fetch_add(1, std::memory_order_relaxed);

        const std::uintptr_t target =
            g_current_target.load(std::memory_order_relaxed);
        if (target == 0)
            g_draw_without_rt.fetch_add(1, std::memory_order_relaxed);
        capture::record_draw(target, indexed);
        if (!indexed)
            capture::record_screen_pass(target,
                g_current_shader.load(std::memory_order_relaxed), elements);
    }

    void STDMETHODCALLTYPE hooked_targets(
        ID3D11DeviceContext *context, UINT count,
        ID3D11RenderTargetView *const *views, ID3D11DepthStencilView *depth)
    {
        CallbackGuard guard;
        if (is_engine_context(context))
        {
            const auto view = (count != 0 && views != nullptr) ? views[0] : nullptr;
            g_current_target.store(
                reinterpret_cast<std::uintptr_t>(view), std::memory_order_relaxed);
            g_rt_sets.fetch_add(1, std::memory_order_relaxed);
            capture::record_target();
            if (view != nullptr)
            {
                g_rt_non_null.fetch_add(1, std::memory_order_relaxed);

                const auto target = reinterpret_cast<std::uintptr_t>(view);
                if (capture::target_meta_needed(target))
                {
                    D3D11_RENDER_TARGET_VIEW_DESC view_desc{};
                    view->GetDesc(&view_desc);

                    ID3D11Resource *resource = nullptr;
                    view->GetResource(&resource);
                    const auto resource_id =
                        reinterpret_cast<std::uintptr_t>(resource);
                    UINT width = 0;
                    UINT height = 0;
                    UINT samples = 0;
                    DXGI_FORMAT texture_format = DXGI_FORMAT_UNKNOWN;

                    if (resource != nullptr)
                    {
                        ID3D11Texture2D *texture = nullptr;
                        if (SUCCEEDED(resource->QueryInterface(
                                IID_PPV_ARGS(&texture))) && texture != nullptr)
                        {
                            D3D11_TEXTURE2D_DESC texture_desc{};
                            texture->GetDesc(&texture_desc);
                            width = texture_desc.Width;
                            height = texture_desc.Height;
                            texture_format = texture_desc.Format;
                            samples = texture_desc.SampleDesc.Count;
                            texture->Release();
                        }
                        resource->Release();
                    }

                    capture::record_target_meta(target, resource_id,
                        width, height, static_cast<std::uint32_t>(view_desc.Format),
                        static_cast<std::uint32_t>(texture_format), samples);
                }
            }
        }
        g_original_targets(context, count, views, depth);
    }

    void STDMETHODCALLTYPE hooked_draw(
        ID3D11DeviceContext *context, UINT vertices, UINT start_vertex)
    {
        CallbackGuard guard;
        record_draw(context, false, vertices);
        if (is_engine_context(context) &&
            capture::should_skip_draw(
                g_current_target.load(std::memory_order_relaxed),
                g_current_shader.load(std::memory_order_relaxed), vertices))
            return;
        g_original_draw(context, vertices, start_vertex);
    }

    void STDMETHODCALLTYPE hooked_indexed(
        ID3D11DeviceContext *context, UINT indices,
        UINT start_index, INT base_vertex)
    {
        CallbackGuard guard;
        record_draw(context, true, indices);
        g_original_indexed(context, indices, start_index, base_vertex);
    }

    std::string hook_error(const char *action, MH_STATUS result)
    {
        return std::string("error:engine-pipeline-") + action +
            ":" + MH_StatusToString(result);
    }

    void clear_hook_state()
    {
        g_targets = {};
        g_original_targets = nullptr;
        g_original_draw = nullptr;
        g_original_indexed = nullptr;
        g_context.store(0, std::memory_order_release);
        g_current_target.store(0, std::memory_order_relaxed);
        g_current_shader.store(0, std::memory_order_relaxed);
        g_active = false;
        g_route.clear();
    }

    std::string module_for(void *function)
    {
        HMODULE module = nullptr;
        const DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;

        if (!GetModuleHandleExW(flags,
                reinterpret_cast<LPCWSTR>(function), &module) || module == nullptr)
            return "unknown";

        wchar_t path[MAX_PATH] = {};
        if (GetModuleFileNameW(module, path, MAX_PATH) == 0)
            return "unknown";

        const wchar_t *name = std::wcsrchr(path, L'\\');
        name = name != nullptr ? name + 1 : path;

        std::string result;
        for (const wchar_t *p = name; *p != 0 && result.size() < 48; ++p)
            result += (*p < 128) ? static_cast<char>(*p) : '?';
        return result;
    }

    std::string hook_targets(const std::array<void *, 3> &targets)
    {
        const std::array<void *, 3> callbacks{
            reinterpret_cast<void *>(&hooked_targets),
            reinterpret_cast<void *>(&hooked_draw),
            reinterpret_cast<void *>(&hooked_indexed)
        };
        std::array<void *, 3> originals{};

        std::size_t created = 0;
        for (; created < targets.size(); ++created)
        {
            const MH_STATUS result =
                MH_CreateHook(targets[created], callbacks[created], &originals[created]);
            if (result != MH_OK)
            {
                for (std::size_t i = 0; i < created; ++i)
                    MH_RemoveHook(targets[i]);
                return hook_error("create", result);
            }
        }

        g_targets = targets;
        g_original_targets =
            reinterpret_cast<OMSetRenderTargetsFunction>(originals[0]);
        g_original_draw = reinterpret_cast<DrawFunction>(originals[1]);
        g_original_indexed = reinterpret_cast<DrawIndexedFunction>(originals[2]);

        std::size_t enabled = 0;
        for (; enabled < targets.size(); ++enabled)
        {
            const MH_STATUS result = MH_EnableHook(targets[enabled]);
            if (result == MH_OK)
                continue;

            for (std::size_t i = 0; i < enabled; ++i)
                MH_DisableHook(targets[i]);

            const ULONGLONG started = GetTickCount64();
            while (g_in_flight.load(std::memory_order_acquire) != 0 &&
                   GetTickCount64() - started < 2000)
                Sleep(1);

            if (g_in_flight.load(std::memory_order_acquire) != 0)
                return "error:engine-pipeline-drain-timeout";

            for (void *target : targets)
                MH_RemoveHook(target);

            clear_hook_state();
            return hook_error("enable", result);
        }

        g_active = true;
        return "pipeline=active;route=" + g_route;
    }
}

std::string attach()
{
    if (g_active)
        return status();

    if (g_targets[0] != nullptr)
        return "error:engine-pipeline-needs-cleanup";

    HMODULE executable = GetModuleHandleW(nullptr);
    if (executable == nullptr)
        return "error:engine-pipeline-no-executable";

    auto acquire = reinterpret_cast<GraphicsLock>(
        GetProcAddress(executable, "RVExtensionGLock"));
    if (acquire == nullptr)
        return "error:engine-pipeline-no-lock";

    std::array<void *, 3> targets{};
    std::uintptr_t context_address = 0;
    {
        ScopedGraphicsLock lock{acquire()};
        if (lock.guard == nullptr)
            return "error:engine-pipeline-lock-unavailable";

        const engine::Snapshot state = engine::snapshot();
        if (state.context == nullptr || state.device == nullptr)
            return "error:engine-pipeline-no-context";

        auto *context = const_cast<ID3D11DeviceContext *>(state.context);
        void **vtable = *reinterpret_cast<void ***>(context);

        // ID3D11DeviceContext vtable: DrawIndexed=12, Draw=13, OMSetRenderTargets=33.
        targets = {vtable[33], vtable[13], vtable[12]};
        context_address = reinterpret_cast<std::uintptr_t>(context);
    }

    if (context_address == 0 || targets[0] == nullptr ||
        targets[1] == nullptr || targets[2] == nullptr ||
        targets[0] == targets[1] || targets[0] == targets[2] ||
        targets[1] == targets[2])
        return "error:engine-pipeline-invalid-vtable";

    g_route = module_for(targets[0]);
    g_context.store(context_address, std::memory_order_release);
    g_rt_sets.store(0, std::memory_order_relaxed);
    g_rt_non_null.store(0, std::memory_order_relaxed);
    g_draw_calls.store(0, std::memory_order_relaxed);
    g_indexed_calls.store(0, std::memory_order_relaxed);
    g_draw_without_rt.store(0, std::memory_order_relaxed);
    g_current_shader.store(0, std::memory_order_relaxed);
    g_ps_binds.store(0, std::memory_order_relaxed);
    capture::reset();
    return hook_targets(targets);
}

void record_present() noexcept
{
    capture::record_present();
}

std::string sample_control(const char *mode)
{
    if (!g_active)
        return "error:pipeline-not-active";
    return capture::set_mode(mode);
}

std::string sample_status()
{
    return capture::status();
}

std::string sample_compare()
{
    if (!g_active)
        return "error:pipeline-not-active";
    return capture::compare();
}

void record_shader_binding(ID3D11DeviceContext *context,
    ID3D11PixelShader *shader) noexcept
{
    if (!is_engine_context(context))
        return;
    g_current_shader.store(
        reinterpret_cast<std::uintptr_t>(shader), std::memory_order_relaxed);
    g_ps_binds.fetch_add(1, std::memory_order_relaxed);
}

std::string pass_status()
{
    return std::string("psBinds=") +
        std::to_string(g_ps_binds.load(std::memory_order_relaxed)) +
        ";" + capture::pass_status();
}

std::string pass_compare()
{
    if (!g_active)
        return "error:pipeline-not-active";
    return capture::pass_compare();
}

std::string pass_target_info()
{
    if (!g_active)
        return "error:pipeline-not-active";
    return capture::pass_target_info();
}

std::string arm_pass_probe(unsigned rank)
{
    if (!g_active)
        return "error:pipeline-not-active";
    return capture::arm_probe(rank);
}

std::string pass_probe_status()
{
    return capture::probe_status();
}

std::string stop_pass_probe()
{
    return capture::disarm_probe();
}

std::string status()
{
    return std::string("pipeline=") + (g_active ? "active" : "stopped") +
        ";route=" + (g_route.empty() ? "none" : g_route) +
        ";rtSets=" + std::to_string(g_rt_sets.load(std::memory_order_relaxed)) +
        ";rt0=" + std::to_string(g_rt_non_null.load(std::memory_order_relaxed)) +
        ";draw=" + std::to_string(g_draw_calls.load(std::memory_order_relaxed)) +
        ";indexed=" + std::to_string(g_indexed_calls.load(std::memory_order_relaxed)) +
        ";drawNoRT=" + std::to_string(g_draw_without_rt.load(std::memory_order_relaxed)) +
        ";psBinds=" + std::to_string(g_ps_binds.load(std::memory_order_relaxed));
}

bool has_in_flight() noexcept
{
    return g_in_flight.load(std::memory_order_acquire) != 0;
}

std::string after_disable()
{
    capture::disarm_probe();
    capture::set_mode("pause");
    if (has_in_flight())
        return "error:engine-pipeline-still-active";

    for (void *&target : g_targets)
    {
        if (target == nullptr)
            continue;
        const MH_STATUS result = MH_RemoveHook(target);
        if (result != MH_OK)
            return hook_error("remove", result);
        target = nullptr;
    }
    clear_hook_state();
    return {};
}
}
