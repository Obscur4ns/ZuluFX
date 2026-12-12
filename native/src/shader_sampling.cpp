// Compare pixel-shader bindings with NVGs off and on.
// Shader IDs are in-process pointer identities, not persistent shader hashes.
// Collection is bounded and lock-free on the graphics thread.

#include "shader_sampling.hpp"
#include "shader_identity.hpp"

#include <Windows.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace zulufx::graphics::sampling
{
namespace
{
    constexpr std::size_t kSlots = 4096;
    constexpr std::size_t kTopCandidates = 6;
    constexpr std::size_t kDeviceSlots = 16;

    struct ShaderCount
    {
        std::atomic<std::uintptr_t> identity{0};
        std::atomic<std::uintptr_t> owning_device{0};
        std::atomic<std::uintptr_t> create_entry{0};
        std::atomic<std::uint64_t> bindings{0};
    };

    struct DeviceCount
    {
        std::atomic<std::uintptr_t> device{0};
        std::atomic<std::uint64_t> creations{0};
    };

    using Table = std::array<ShaderCount, kSlots>;

    Table g_off{};
    Table g_on{};
    // Whole-session bindings, including periods when off/on sampling is paused.
    // This table is bounded and updated without a fingerprint lookup on each bind.
    Table g_seen{};
    std::array<DeviceCount, kDeviceSlots> g_creation_devices{};
    // Keep one reference to the actual rendering device while observing.
    // The reference is obtained from the first live bound shader.
    std::atomic<ID3D11Device *> g_game_device{nullptr};

    // 0 = paused, 1 = NVGs off, 2 = NVGs on.
    std::atomic<unsigned int> g_mode{0};
    std::atomic<std::uint64_t> g_off_frames{0};
    std::atomic<std::uint64_t> g_on_frames{0};
    std::atomic<std::uint64_t> g_off_binds{0};
    std::atomic<std::uint64_t> g_on_binds{0};
    std::atomic<std::uint64_t> g_dropped{0};
    std::atomic<std::uint64_t> g_seen_dropped{0};
    std::atomic<std::uint64_t> g_seen_binds{0};
    std::atomic<std::uint64_t> g_creation_devices_dropped{0};

    std::size_t hash_identity(std::uintptr_t identity) noexcept
    {
        return static_cast<std::size_t>(
            ((identity >> 4) ^ (identity >> 16) ^ (identity >> 32)) % kSlots);
    }

    std::string module_for_address(std::uintptr_t address)
    {
        if (address == 0)
            return "none";

        HMODULE module = nullptr;
        constexpr DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;

        if (!GetModuleHandleExW(
            flags, reinterpret_cast<LPCWSTR>(address), &module) ||
            module == nullptr)
            return "unmapped";

        char path[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameA(module, path, MAX_PATH);
        if (length == 0 || length >= MAX_PATH)
            return "name-unavailable";

        const char *basename = std::strrchr(path, '\\');
        return basename != nullptr ? basename + 1 : path;
    }

    std::uintptr_t get_shader_device(
        ID3D11PixelShader *shader, std::uintptr_t *create_entry = nullptr) noexcept
    {
        if (shader == nullptr)
            return 0;

        ID3D11Device *device = nullptr;
        shader->GetDevice(&device);
        if (device == nullptr)
            return 0;

        const auto key = reinterpret_cast<std::uintptr_t>(device);

        ID3D11Device *expected = nullptr;
        if (!g_game_device.compare_exchange_strong(
            expected, device, std::memory_order_acq_rel,
            std::memory_order_acquire))
        {
            device->Release();
        }
        // The winning GetDevice reference is retained until the observer stops.

        if (create_entry != nullptr)
        {
            // ID3D11Device::CreatePixelShader occupies COM vtable slot 15.
            void **vtable = *reinterpret_cast<void ***>(device);
            *create_entry = reinterpret_cast<std::uintptr_t>(vtable[15]);
        }

        return key;
    }

    void add_shader(
        Table &table, std::uintptr_t identity,
        std::atomic<std::uint64_t> &dropped,
        ID3D11PixelShader *device_source = nullptr) noexcept
    {
        const std::size_t start = hash_identity(identity);

        for (std::size_t step = 0; step != kSlots; ++step)
        {
            ShaderCount &entry = table[(start + step) % kSlots];
            std::uintptr_t existing = entry.identity.load(std::memory_order_acquire);

            if (existing == 0)
            {
                std::uintptr_t expected = 0;
                if (entry.identity.compare_exchange_strong(
                    expected, identity, std::memory_order_acq_rel,
                    std::memory_order_acquire))
                {
                    existing = identity;
                    if (device_source != nullptr)
                    {
                        std::uintptr_t create_entry = 0;
                        const auto device = get_shader_device(device_source, &create_entry);
                        entry.create_entry.store(create_entry, std::memory_order_release);
                        entry.owning_device.store(device, std::memory_order_release);
                    }
                }
                else
                {
                    existing = expected;
                }
            }

            if (existing == identity)
            {
                entry.bindings.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }

        dropped.fetch_add(1, std::memory_order_relaxed);
    }

    std::uint64_t find_bindings(const Table &table, std::uintptr_t identity) noexcept
    {
        const std::size_t start = hash_identity(identity);

        for (std::size_t step = 0; step != kSlots; ++step)
        {
            const ShaderCount &entry = table[(start + step) % kSlots];
            const std::uintptr_t key = entry.identity.load(std::memory_order_acquire);
            if (key == identity)
                return entry.bindings.load(std::memory_order_relaxed);
            if (key == 0)
                return 0;
        }

        return 0;
    }

    struct Candidate
    {
        std::uintptr_t identity = 0;
        double off_per_100_frames = 0.0;
        double on_per_100_frames = 0.0;
        double increase = 0.0;
    };
}

ID3D11Device *borrowed_game_device() noexcept
{
    return g_game_device.load(std::memory_order_acquire);
}

std::uintptr_t game_create_entry() noexcept
{
    ID3D11Device *device = borrowed_game_device();
    if (device == nullptr)
        return 0;

    void **vtable = *reinterpret_cast<void ***>(device);
    return reinterpret_cast<std::uintptr_t>(vtable[15]);
}

void release_game_device() noexcept
{
    // Called only after hooks have been disabled and in-flight callbacks drained.
    ID3D11Device *device = g_game_device.exchange(
        nullptr, std::memory_order_acq_rel);
    if (device != nullptr)
        device->Release();
}

void reset() noexcept
{
    // Only call before hooks are enabled, with no callbacks in flight.
    release_game_device();
    g_mode.store(0, std::memory_order_release);

    for (std::size_t i = 0; i < kSlots; ++i)
    {
        g_off[i].bindings.store(0, std::memory_order_relaxed);
        g_on[i].bindings.store(0, std::memory_order_relaxed);
        g_seen[i].bindings.store(0, std::memory_order_relaxed);
        g_off[i].owning_device.store(0, std::memory_order_relaxed);
        g_on[i].owning_device.store(0, std::memory_order_relaxed);
        g_seen[i].owning_device.store(0, std::memory_order_relaxed);
        g_off[i].create_entry.store(0, std::memory_order_relaxed);
        g_on[i].create_entry.store(0, std::memory_order_relaxed);
        g_seen[i].create_entry.store(0, std::memory_order_relaxed);
        g_off[i].identity.store(0, std::memory_order_release);
        g_on[i].identity.store(0, std::memory_order_release);
        g_seen[i].identity.store(0, std::memory_order_release);
    }

    g_off_frames.store(0, std::memory_order_relaxed);
    g_on_frames.store(0, std::memory_order_relaxed);
    g_off_binds.store(0, std::memory_order_relaxed);
    g_on_binds.store(0, std::memory_order_relaxed);
    g_dropped.store(0, std::memory_order_relaxed);
    g_seen_dropped.store(0, std::memory_order_relaxed);
    g_seen_binds.store(0, std::memory_order_relaxed);
    g_creation_devices_dropped.store(0, std::memory_order_relaxed);

    for (auto &slot : g_creation_devices)
    {
        slot.creations.store(0, std::memory_order_relaxed);
        slot.device.store(0, std::memory_order_release);
    }
}

void record_present() noexcept
{
    const unsigned int mode = g_mode.load(std::memory_order_relaxed);

    if (mode == 1)
        g_off_frames.fetch_add(1, std::memory_order_relaxed);
    else if (mode == 2)
        g_on_frames.fetch_add(1, std::memory_order_relaxed);
}

void record_shader(ID3D11PixelShader *shader) noexcept
{
    if (shader == nullptr)
        return;

    const std::uintptr_t key = reinterpret_cast<std::uintptr_t>(shader);
    g_seen_binds.fetch_add(1, std::memory_order_relaxed);
    add_shader(g_seen, key, g_seen_dropped, shader);

    const unsigned int mode = g_mode.load(std::memory_order_relaxed);
    if (mode == 1)
    {
        g_off_binds.fetch_add(1, std::memory_order_relaxed);
        add_shader(g_off, key, g_dropped);
    }
    else if (mode == 2)
    {
        g_on_binds.fetch_add(1, std::memory_order_relaxed);
        add_shader(g_on, key, g_dropped);
    }
}

void record_created_shader(ID3D11PixelShader *shader) noexcept
{
    const auto device_key = get_shader_device(shader);
    if (device_key == 0)
        return;

    for (auto &slot : g_creation_devices)
    {
        auto key = slot.device.load(std::memory_order_acquire);
        if (key == 0)
        {
            std::uintptr_t expected = 0;
            if (slot.device.compare_exchange_strong(
                expected, device_key, std::memory_order_acq_rel,
                std::memory_order_acquire))
                key = device_key;
            else
                key = expected;
        }

        if (key == device_key)
        {
            slot.creations.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }

    g_creation_devices_dropped.fetch_add(1, std::memory_order_relaxed);
}

std::string set_mode(const char *mode)
{
    if (mode == nullptr)
        return "error:sample-mode";

    if (std::strcmp(mode, "off") == 0)
    {
        g_mode.store(1, std::memory_order_release);
        return "sample=off";
    }

    if (std::strcmp(mode, "on") == 0)
    {
        g_mode.store(2, std::memory_order_release);
        return "sample=on";
    }

    if (std::strcmp(mode, "pause") == 0)
    {
        g_mode.store(0, std::memory_order_release);
        return "sample=paused";
    }

    return "error:sample-mode";
}

std::string status()
{
    const unsigned int mode = g_mode.load(std::memory_order_acquire);
    const char *label = mode == 1 ? "off" : mode == 2 ? "on" : "paused";

    return std::string("sample=") + label +
        ";off_frames=" + std::to_string(g_off_frames.load(std::memory_order_relaxed)) +
        ";on_frames=" + std::to_string(g_on_frames.load(std::memory_order_relaxed)) +
        ";off_binds=" + std::to_string(g_off_binds.load(std::memory_order_relaxed)) +
        ";on_binds=" + std::to_string(g_on_binds.load(std::memory_order_relaxed)) +
        ";dropped=" + std::to_string(g_dropped.load(std::memory_order_relaxed));
}

std::string compare()
{
    if (g_mode.load(std::memory_order_acquire) != 0)
        return "error:pause-sampling-first";

    const std::uint64_t off_frames = g_off_frames.load(std::memory_order_relaxed);
    const std::uint64_t on_frames = g_on_frames.load(std::memory_order_relaxed);

    if (off_frames < 30 || on_frames < 30)
        return "error:need-at-least-30-frames-per-mode";

    std::array<Candidate, kTopCandidates> best{};

    for (const ShaderCount &entry : g_on)
    {
        const std::uintptr_t key = entry.identity.load(std::memory_order_acquire);
        if (key == 0)
            continue;

        const std::uint64_t on_binds = entry.bindings.load(std::memory_order_relaxed);
        if (on_binds < 3)
            continue;

        const std::uint64_t off_binds = find_bindings(g_off, key);
        const double on_rate = 100.0 * static_cast<double>(on_binds) /
            static_cast<double>(on_frames);
        const double off_rate = 100.0 * static_cast<double>(off_binds) /
            static_cast<double>(off_frames);
        const double delta = on_rate - off_rate;

        if (delta <= 0.05)
            continue;

        for (std::size_t i = 0; i < best.size(); ++i)
        {
            if (delta > best[i].increase)
            {
                for (std::size_t j = best.size() - 1; j > i; --j)
                    best[j] = best[j - 1];

                best[i] = {key, off_rate, on_rate, delta};
                break;
            }
        }
    }

    std::string result = "candidates(off/on per100f):";
    unsigned int count = 0;

    for (const Candidate &candidate : best)
    {
        if (candidate.identity == 0)
            break;

        char line[112] = {};
        const std::uint64_t hash = identity::hash_for(
            reinterpret_cast<ID3D11PixelShader *>(candidate.identity));

        if (hash != 0)
        {
            std::snprintf(line, sizeof(line), "%s%llX@%016llX=%.2f/%.2f",
                count == 0 ? "" : ",",
                static_cast<unsigned long long>(candidate.identity),
                static_cast<unsigned long long>(hash),
                candidate.off_per_100_frames, candidate.on_per_100_frames);
        }
        else
        {
            std::snprintf(line, sizeof(line), "%s%llX@unknown=%.2f/%.2f",
                count == 0 ? "" : ",",
                static_cast<unsigned long long>(candidate.identity),
                candidate.off_per_100_frames, candidate.on_per_100_frames);
        }

        result += line;
        ++count;
    }

    if (count == 0)
        result += "none";

    return result;
}

struct ModeCoverage
{
    std::uint64_t objects = 0;
    std::uint64_t known_objects = 0;
    std::uint64_t bindings = 0;
    std::uint64_t known_bindings = 0;
};

static ModeCoverage summarize_mode(const Table &table)
{
    ModeCoverage result;

    for (const ShaderCount &entry : table)
    {
        const auto key = entry.identity.load(std::memory_order_acquire);
        if (key == 0)
            continue;

        const auto count = entry.bindings.load(std::memory_order_relaxed);
        if (count == 0)
            continue;

        ++result.objects;
        result.bindings += count;

        if (identity::hash_for(reinterpret_cast<ID3D11PixelShader *>(key)) != 0)
        {
            ++result.known_objects;
            result.known_bindings += count;
        }
    }

    return result;
}

std::string sample_coverage()
{
    if (g_mode.load(std::memory_order_acquire) != 0)
        return "error:pause-sampling-first";

    const auto off_frames = g_off_frames.load(std::memory_order_relaxed);
    const auto on_frames = g_on_frames.load(std::memory_order_relaxed);
    if (off_frames < 30 || on_frames < 30)
        return "error:need-at-least-30-frames-per-mode";

    // Fingerprint checks happen only when requested, never in a draw callback.
    const auto off = summarize_mode(g_off);
    const auto on = summarize_mode(g_on);

    return "off=" + std::to_string(off.known_objects) +
        "/" + std::to_string(off.objects) +
        "obj," + std::to_string(off.known_bindings) +
        "/" + std::to_string(off.bindings) +
        "bind;on=" + std::to_string(on.known_objects) +
        "/" + std::to_string(on.objects) +
        "obj," + std::to_string(on.known_bindings) +
        "/" + std::to_string(on.bindings) +
        "bind;dropped=" +
        std::to_string(g_dropped.load(std::memory_order_relaxed));
}

std::string device_coverage()
{
    // Shader->GetDevice is called only on first observed binding, while
    // the shader object is known to be alive; never from this report.
    struct DeviceSummary
    {
        std::uintptr_t key = 0;
        std::uint64_t created = 0;
        std::uint64_t objects = 0;
        std::uint64_t known_objects = 0;
        std::uint64_t binds = 0;
        std::uint64_t known_binds = 0;
    };

    std::array<DeviceSummary, kDeviceSlots * 2> devices{};
    std::size_t used = 0;
    std::uint64_t unassigned_objects = 0;

    auto get_summary = [&](std::uintptr_t key) -> DeviceSummary *
    {
        if (key == 0)
            return nullptr;

        for (std::size_t i = 0; i < used; ++i)
            if (devices[i].key == key)
                return &devices[i];

        if (used == devices.size())
            return nullptr;

        DeviceSummary &item = devices[used++];
        item.key = key;
        return &item;
    };

    for (const auto &entry : g_creation_devices)
    {
        const auto key = entry.device.load(std::memory_order_acquire);
        const auto created = entry.creations.load(std::memory_order_relaxed);
        if (auto *summary = get_summary(key))
            summary->created += created;
    }

    for (const auto &entry : g_seen)
    {
        const auto shader = entry.identity.load(std::memory_order_acquire);
        if (shader == 0)
            continue;

        const auto device = entry.owning_device.load(std::memory_order_acquire);
        const auto count = entry.bindings.load(std::memory_order_relaxed);
        auto *summary = get_summary(device);
        if (summary == nullptr)
        {
            ++unassigned_objects;
            continue;
        }

        ++summary->objects;
        summary->binds += count;

        if (identity::hash_for(reinterpret_cast<ID3D11PixelShader *>(shader)) != 0)
        {
            ++summary->known_objects;
            summary->known_binds += count;
        }
    }

    std::size_t created_devices = 0;
    std::size_t bound_devices = 0;
    std::uint64_t total_created = 0;
    std::uint64_t total_binds = 0;
    std::size_t primary = 0;

    for (std::size_t i = 0; i < used; ++i)
    {
        const auto &item = devices[i];
        if (item.created != 0)
            ++created_devices;
        if (item.objects != 0)
            ++bound_devices;
        total_created += item.created;
        total_binds += item.binds;
        if (item.binds > devices[primary].binds)
            primary = i;
    }

    if (used == 0 || devices[primary].binds == 0)
        return "error:no-device-bindings";

    const auto &main = devices[primary];
    char key[32] = {};
    std::snprintf(key, sizeof(key), "%llX",
        static_cast<unsigned long long>(main.key));

    return std::string("createdDevices=") + std::to_string(created_devices) +
        ";boundDevices=" + std::to_string(bound_devices) +
        ";main=" + key +
        ";created=" + std::to_string(main.created) +
        ";objects=" + std::to_string(main.objects) +
        ";known=" + std::to_string(main.known_objects) +
        ";binds=" + std::to_string(main.binds) +
        ";knownBinds=" + std::to_string(main.known_binds) +
        ";otherCreated=" + std::to_string(total_created - main.created) +
        ";otherBinds=" + std::to_string(total_binds - main.binds) +
        ";unassigned=" + std::to_string(unassigned_objects) +
        ";dropped=" + std::to_string(g_seen_dropped.load(std::memory_order_relaxed) +
            g_creation_devices_dropped.load(std::memory_order_relaxed));
}

std::string shader_routes(std::uintptr_t hooked_target)
{
    if (hooked_target == 0)
        return "error:observer-not-active";

    std::uint64_t known_match = 0;
    std::uint64_t known_other = 0;
    std::uint64_t unknown_match = 0;
    std::uint64_t unknown_other = 0;
    std::uint64_t no_route = 0;
    std::uintptr_t other_entry = 0;

    for (const ShaderCount &entry : g_seen)
    {
        const auto shader = entry.identity.load(std::memory_order_acquire);
        if (shader == 0 || entry.bindings.load(std::memory_order_relaxed) == 0)
            continue;

        const auto path = entry.create_entry.load(std::memory_order_acquire);
        if (path == 0)
        {
            ++no_route;
            continue;
        }

        const bool known = identity::hash_for(
            reinterpret_cast<ID3D11PixelShader *>(shader)) != 0;

        if (path == hooked_target)
        {
            if (known)
                ++known_match;
            else
                ++unknown_match;
        }
        else
        {
            if (known)
                ++known_other;
            else
                ++unknown_other;
            if (other_entry == 0)
                other_entry = path;
        }
    }

    char hook_text[32] = {};
    char other_text[32] = {};
    std::snprintf(hook_text, sizeof(hook_text), "%llX",
        static_cast<unsigned long long>(hooked_target));
    std::snprintf(other_text, sizeof(other_text), "%llX",
        static_cast<unsigned long long>(other_entry));

    return std::string("hook=") + hook_text +
        ";knownMatch=" + std::to_string(known_match) +
        ";knownOther=" + std::to_string(known_other) +
        ";unknownMatch=" + std::to_string(unknown_match) +
        ";unknownOther=" + std::to_string(unknown_other) +
        ";noRoute=" + std::to_string(no_route) +
        ";otherEntry=" + other_text;
}

std::string shader_modules(std::uintptr_t hooked_target)
{
    if (hooked_target == 0)
        return "error:observer-not-active";

    // Identify the module containing each entry point. Never call either
    // function or inspect shader bytecode; only resolve module ownership.
    std::uintptr_t primary_route = 0;
    std::uint64_t primary_count = 0;
    std::uint64_t other_count = 0;
    std::uint64_t no_route = 0;
    std::uint64_t sampled = 0;

    // The prior shader-routes diagnostic provides exact route counts.
    // This command selects the first observed route as a representative;
    // if other entry addresses exist, report their count separately.
    for (const ShaderCount &entry : g_seen)
    {
        const auto shader = entry.identity.load(std::memory_order_acquire);
        if (shader == 0 || entry.bindings.load(std::memory_order_relaxed) == 0)
            continue;

        ++sampled;
        const auto route = entry.create_entry.load(std::memory_order_acquire);
        if (route == 0)
        {
            ++no_route;
        }
        else if (primary_route == 0)
        {
            primary_route = route;
            ++primary_count;
        }
        else if (route == primary_route)
        {
            ++primary_count;
        }
        else
        {
            ++other_count;
        }
    }

    if (primary_route == 0)
        return "error:no-route-observations";

    const auto hook_module = module_for_address(hooked_target);
    const auto device_module = module_for_address(primary_route);
    const bool both_mapped = hook_module != "unmapped" &&
        device_module != "unmapped" &&
        hook_module != "name-unavailable" &&
        device_module != "name-unavailable";

    return "hookModule=" + hook_module +
        ";deviceModule=" + device_module +
        ";sameModule=" + std::to_string(both_mapped && hook_module == device_module ? 1 : 0) +
        ";routeObjects=" + std::to_string(primary_count) +
        ";otherRouteObjects=" + std::to_string(other_count) +
        ";noRoute=" + std::to_string(no_route) +
        ";total=" + std::to_string(sampled);
}

std::string coverage()
{
    // No bytecode reads or mutex acquisition happen in the PSSetShader callback.
    // A report can be taken while observing, but is only a near-current snapshot.
    std::uint64_t objects = 0;
    std::uint64_t known_objects = 0;
    std::uint64_t known_binds = 0;

    for (const ShaderCount &entry : g_seen)
    {
        const std::uintptr_t key = entry.identity.load(std::memory_order_acquire);
        if (key == 0)
            continue;

        const std::uint64_t count = entry.bindings.load(std::memory_order_relaxed);
        if (count == 0)
            continue;

        ++objects;
        if (identity::hash_for(reinterpret_cast<ID3D11PixelShader *>(key)) != 0)
        {
            ++known_objects;
            known_binds += count;
        }
    }

    return "objects=" + std::to_string(objects) +
        ";known=" + std::to_string(known_objects) +
        ";binds=" + std::to_string(g_seen_binds.load(std::memory_order_relaxed)) +
        ";knownBinds=" + std::to_string(known_binds) +
        ";dropped=" + std::to_string(g_seen_dropped.load(std::memory_order_relaxed));
}

}
