// Compare pixel-shader bindings with NVGs off and on.
// Shader IDs are in-process pointer identities, not persistent shader hashes.
// Collection is bounded and lock-free on the graphics thread.

#include "shader_sampling.hpp"
#include "shader_identity.hpp"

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

    struct ShaderCount
    {
        std::atomic<std::uintptr_t> identity{0};
        std::atomic<std::uint64_t> bindings{0};
    };

    using Table = std::array<ShaderCount, kSlots>;

    Table g_off{};
    Table g_on{};
    // Whole-session bindings, including periods when off/on sampling is paused.
    // This table is bounded and updated without a fingerprint lookup on each bind.
    Table g_seen{};

    // 0 = paused, 1 = NVGs off, 2 = NVGs on.
    std::atomic<unsigned int> g_mode{0};
    std::atomic<std::uint64_t> g_off_frames{0};
    std::atomic<std::uint64_t> g_on_frames{0};
    std::atomic<std::uint64_t> g_off_binds{0};
    std::atomic<std::uint64_t> g_on_binds{0};
    std::atomic<std::uint64_t> g_dropped{0};
    std::atomic<std::uint64_t> g_seen_dropped{0};
    std::atomic<std::uint64_t> g_seen_binds{0};

    std::size_t hash_identity(std::uintptr_t identity) noexcept
    {
        return static_cast<std::size_t>(
            ((identity >> 4) ^ (identity >> 16) ^ (identity >> 32)) % kSlots);
    }

    void add_shader(
        Table &table, std::uintptr_t identity,
        std::atomic<std::uint64_t> &dropped) noexcept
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

void reset() noexcept
{
    // Only call before hooks are enabled, with no callbacks in flight.
    g_mode.store(0, std::memory_order_release);

    for (std::size_t i = 0; i < kSlots; ++i)
    {
        g_off[i].bindings.store(0, std::memory_order_relaxed);
        g_on[i].bindings.store(0, std::memory_order_relaxed);
        g_seen[i].bindings.store(0, std::memory_order_relaxed);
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
    add_shader(g_seen, key, g_seen_dropped);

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
