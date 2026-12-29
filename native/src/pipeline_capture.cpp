// Bounded, allocation-free collection of NVG-off/on render-target usage.
// In-process render-target pointers are temporary identities, not cache keys.

#include "pipeline_capture.hpp"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <algorithm>

namespace zulufx::graphics::pipeline::capture
{
namespace
{
    constexpr std::size_t kSlots = 2048;
    constexpr std::size_t kTop = 5;
    constexpr std::size_t kPassSlots = 4096;
    constexpr std::size_t kMetaSlots = 4096;

    struct TargetSlot
    {
        std::atomic<std::uintptr_t> target{0};
        std::atomic<std::uint64_t> draws{0};
    };

    struct PassSlot
    {
        std::atomic<std::uint64_t> key{0};
        std::atomic<std::uintptr_t> shader{0};
        std::atomic<std::uintptr_t> target{0};
        std::atomic<std::uint64_t> draws{0};
    };

    struct TargetMeta
    {
        std::atomic<std::uintptr_t> target{0};
        std::atomic<std::uintptr_t> resource{0};
        std::atomic<std::uint32_t> width{0};
        std::atomic<std::uint32_t> height{0};
        std::atomic<std::uint32_t> rtv_format{0};
        std::atomic<std::uint32_t> texture_format{0};
        std::atomic<std::uint32_t> samples{0};
        std::atomic<bool> ready{false};
    };

    struct Sample
    {
        std::atomic<std::uint64_t> frames{0};
        std::atomic<std::uint64_t> target_sets{0};
        std::atomic<std::uint64_t> draws{0};
        std::atomic<std::uint64_t> indexed{0};
        std::atomic<std::uint64_t> no_first_target{0};
        std::atomic<std::uint64_t> dropped{0};
        std::atomic<std::uint64_t> screen_draws{0};
        std::atomic<std::uint64_t> pass_dropped{0};
        std::array<TargetSlot, kSlots> targets{};
        std::array<PassSlot, kPassSlots> passes{};
    };

    Sample g_off{};
    Sample g_on{};
    std::array<TargetMeta, kMetaSlots> g_meta{};
    // 0=paused, 1=NVG off, 2=NVG on.
    std::atomic<unsigned> g_mode{0};
    constexpr unsigned kProbeFrames = 240;
    std::atomic<std::uintptr_t> g_probe_target{0};
    std::atomic<std::uintptr_t> g_probe_shader{0};
    std::atomic<unsigned> g_probe_remaining{0};
    std::atomic<unsigned> g_probe_rank{0};
    std::atomic<std::uint64_t> g_probe_suppressed{0};
    std::atomic<std::uint64_t> g_probe_draws{0};
    std::atomic<std::uint64_t> g_probe_small_draws{0};
    std::atomic<std::uint64_t> g_probe_shader_hits{0};
    std::atomic<std::uint64_t> g_probe_target_hits{0};

    Sample *active() noexcept
    {
        const unsigned mode = g_mode.load(std::memory_order_relaxed);
        return mode == 1 ? &g_off : (mode == 2 ? &g_on : nullptr);
    }

    void clear(Sample &sample) noexcept
    {
        sample.frames.store(0, std::memory_order_relaxed);
        sample.target_sets.store(0, std::memory_order_relaxed);
        sample.draws.store(0, std::memory_order_relaxed);
        sample.indexed.store(0, std::memory_order_relaxed);
        sample.no_first_target.store(0, std::memory_order_relaxed);
        sample.dropped.store(0, std::memory_order_relaxed);
        sample.screen_draws.store(0, std::memory_order_relaxed);
        sample.pass_dropped.store(0, std::memory_order_relaxed);
        for (auto &slot : sample.passes)
        {
            slot.draws.store(0, std::memory_order_relaxed);
            slot.shader.store(0, std::memory_order_relaxed);
            slot.target.store(0, std::memory_order_relaxed);
            slot.key.store(0, std::memory_order_relaxed);
        }
        for (auto &slot : sample.targets)
        {
            slot.draws.store(0, std::memory_order_relaxed);
            slot.target.store(0, std::memory_order_relaxed);
        }
    }

    void count_target(Sample &sample, std::uintptr_t target) noexcept
    {
        // Target pointers are aligned. Mix low and high bits to reduce clustering.
        std::size_t bucket = static_cast<std::size_t>(
            ((target >> 4) ^ (target >> 17) ^ (target >> 31)) % kSlots);

        for (std::size_t i = 0; i < kSlots; ++i)
        {
            TargetSlot &slot = sample.targets[(bucket + i) % kSlots];
            std::uintptr_t found = slot.target.load(std::memory_order_acquire);
            if (found == 0)
            {
                std::uintptr_t empty = 0;
                if (slot.target.compare_exchange_strong(
                        empty, target, std::memory_order_acq_rel))
                    found = target;
                else
                    found = empty;
            }
            if (found == target)
            {
                slot.draws.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }
        sample.dropped.fetch_add(1, std::memory_order_relaxed);
    }

    double rate(std::uint64_t count, std::uint64_t frames) noexcept
    {
        return frames == 0 ? 0.0 :
            static_cast<double>(count) * 100.0 / static_cast<double>(frames);
    }

    struct PassCandidate
    {
        std::uint64_t key = 0;
        std::uintptr_t shader = 0;
        std::uintptr_t target = 0;
        std::uint64_t off = 0;
        std::uint64_t on = 0;
        double difference = 0.0;
    };

    struct Candidate
    {
        std::uintptr_t target = 0;
        std::uint64_t off = 0;
        std::uint64_t on = 0;
        double difference = 0.0;
    };
}

void reset() noexcept
{
    // Called before pipeline hooks are enabled. Modes never reset mid-capture.
    g_mode.store(0, std::memory_order_release);
    g_probe_remaining.store(0, std::memory_order_release);
    g_probe_rank.store(0, std::memory_order_relaxed);
    g_probe_shader.store(0, std::memory_order_relaxed);
    g_probe_target.store(0, std::memory_order_relaxed);
    g_probe_suppressed.store(0, std::memory_order_relaxed);
    g_probe_draws.store(0, std::memory_order_relaxed);
    g_probe_small_draws.store(0, std::memory_order_relaxed);
    g_probe_shader_hits.store(0, std::memory_order_relaxed);
    g_probe_target_hits.store(0, std::memory_order_relaxed);
    clear(g_off);
    clear(g_on);
    for (auto &slot : g_meta)
    {
        slot.ready.store(false, std::memory_order_relaxed);
        slot.resource.store(0, std::memory_order_relaxed);
        slot.width.store(0, std::memory_order_relaxed);
        slot.height.store(0, std::memory_order_relaxed);
        slot.rtv_format.store(0, std::memory_order_relaxed);
        slot.texture_format.store(0, std::memory_order_relaxed);
        slot.samples.store(0, std::memory_order_relaxed);
        slot.target.store(0, std::memory_order_relaxed);
    }
}

bool target_meta_needed(std::uintptr_t target) noexcept
{
    if (target == 0 || g_mode.load(std::memory_order_relaxed) == 0)
        return false;

    const std::size_t bucket =
        static_cast<std::size_t>(((target >> 4) ^ (target >> 19)) % kMetaSlots);
    for (std::size_t i = 0; i < kMetaSlots; ++i)
    {
        const auto found =
            g_meta[(bucket + i) % kMetaSlots].target.load(std::memory_order_acquire);
        if (found == target)
            return false;
        if (found == 0)
            return true;
    }
    return false;
}

void record_target_meta(std::uintptr_t target, std::uintptr_t resource,
    std::uint32_t width, std::uint32_t height, std::uint32_t rtv_format,
    std::uint32_t texture_format, std::uint32_t sample_count) noexcept
{
    if (target == 0)
        return;

    const std::size_t bucket =
        static_cast<std::size_t>(((target >> 4) ^ (target >> 19)) % kMetaSlots);
    for (std::size_t i = 0; i < kMetaSlots; ++i)
    {
        TargetMeta &slot = g_meta[(bucket + i) % kMetaSlots];
        auto found = slot.target.load(std::memory_order_acquire);
        if (found == target)
            return;
        if (found == 0)
        {
            std::uintptr_t empty = 0;
            if (!slot.target.compare_exchange_strong(
                    empty, target, std::memory_order_acq_rel))
                continue;

            slot.resource.store(resource, std::memory_order_relaxed);
            slot.width.store(width, std::memory_order_relaxed);
            slot.height.store(height, std::memory_order_relaxed);
            slot.rtv_format.store(rtv_format, std::memory_order_relaxed);
            slot.texture_format.store(texture_format, std::memory_order_relaxed);
            slot.samples.store(sample_count, std::memory_order_relaxed);
            slot.ready.store(true, std::memory_order_release);
            return;
        }
    }
}

void record_present() noexcept
{
    if (Sample *sample = active())
        sample->frames.fetch_add(1, std::memory_order_relaxed);

    unsigned remaining = g_probe_remaining.load(std::memory_order_relaxed);
    while (remaining != 0 && !g_probe_remaining.compare_exchange_weak(
        remaining, remaining - 1, std::memory_order_acq_rel))
    {
    }
}

void record_target() noexcept
{
    if (Sample *sample = active())
        sample->target_sets.fetch_add(1, std::memory_order_relaxed);
}

void record_draw(std::uintptr_t render_target, bool indexed) noexcept
{
    Sample *sample = active();
    if (sample == nullptr)
        return;

    if (indexed)
        sample->indexed.fetch_add(1, std::memory_order_relaxed);
    else
        sample->draws.fetch_add(1, std::memory_order_relaxed);

    if (render_target == 0)
    {
        sample->no_first_target.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    count_target(*sample, render_target);
}

void record_screen_pass(std::uintptr_t render_target,
    std::uintptr_t pixel_shader, std::uint32_t vertex_count) noexcept
{
    if (vertex_count != 3 && vertex_count != 4 && vertex_count != 6)
        return;

    Sample *sample = active();
    if (sample == nullptr)
        return;

    sample->screen_draws.fetch_add(1, std::memory_order_relaxed);
    if (render_target == 0 || pixel_shader == 0)
        return;

    std::uint64_t key = 14695981039346656037ULL;
    key = (key ^ static_cast<std::uint64_t>(pixel_shader)) * 1099511628211ULL;
    key = (key ^ static_cast<std::uint64_t>(render_target)) * 1099511628211ULL;
    if (key == 0)
        key = 1;

    const std::size_t bucket = static_cast<std::size_t>(key % kPassSlots);
    for (std::size_t i = 0; i < kPassSlots; ++i)
    {
        PassSlot &slot = sample->passes[(bucket + i) % kPassSlots];
        std::uint64_t found = slot.key.load(std::memory_order_acquire);
        if (found == 0)
        {
            std::uint64_t empty = 0;
            if (slot.key.compare_exchange_strong(
                    empty, key, std::memory_order_acq_rel))
            {
                slot.shader.store(pixel_shader, std::memory_order_release);
                slot.target.store(render_target, std::memory_order_release);
                found = key;
            }
            else
                found = empty;
        }

        if (found == key)
        {
            slot.draws.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }

    sample->pass_dropped.fetch_add(1, std::memory_order_relaxed);
}

std::string set_mode(const char *mode)
{
    if (std::strcmp(mode, "off") == 0)
    {
        g_probe_remaining.store(0, std::memory_order_release);
        g_probe_rank.store(0, std::memory_order_relaxed);
        g_mode.store(1, std::memory_order_release);
        return "pipelineSample=off";
    }
    if (std::strcmp(mode, "on") == 0)
    {
        g_probe_remaining.store(0, std::memory_order_release);
        g_probe_rank.store(0, std::memory_order_relaxed);
        g_mode.store(2, std::memory_order_release);
        return "pipelineSample=on";
    }
    if (std::strcmp(mode, "pause") == 0)
    {
        g_mode.store(0, std::memory_order_release);
        return "pipelineSample=paused";
    }
    return "error:pipeline-invalid-mode";
}

std::string status()
{
    std::ostringstream out;
    const unsigned mode = g_mode.load(std::memory_order_acquire);
    out << "pipelineSample=" << (mode == 1 ? "off" : mode == 2 ? "on" : "paused")
        << ";frames=" << g_off.frames.load(std::memory_order_relaxed)
        << "/" << g_on.frames.load(std::memory_order_relaxed)
        << ";draw=" << g_off.draws.load(std::memory_order_relaxed)
        << "/" << g_on.draws.load(std::memory_order_relaxed)
        << ";indexed=" << g_off.indexed.load(std::memory_order_relaxed)
        << "/" << g_on.indexed.load(std::memory_order_relaxed)
        << ";rtSets=" << g_off.target_sets.load(std::memory_order_relaxed)
        << "/" << g_on.target_sets.load(std::memory_order_relaxed)
        << ";dropped=" << g_off.dropped.load(std::memory_order_relaxed)
        << "/" << g_on.dropped.load(std::memory_order_relaxed);
    return out.str();
}

std::string compare()
{
    const auto off_frames = g_off.frames.load(std::memory_order_acquire);
    const auto on_frames = g_on.frames.load(std::memory_order_acquire);
    if (off_frames < 30 || on_frames < 30)
        return std::string("error:pipeline-needs-30-frames;") + status();

    std::unordered_map<std::uintptr_t, Candidate> candidates;
    candidates.reserve(kSlots * 2);

    for (const auto &slot : g_off.targets)
    {
        const auto key = slot.target.load(std::memory_order_acquire);
        if (key != 0)
        {
            Candidate &entry = candidates[key];
            entry.target = key;
            entry.off = slot.draws.load(std::memory_order_relaxed);
        }
    }
    for (const auto &slot : g_on.targets)
    {
        const auto key = slot.target.load(std::memory_order_acquire);
        if (key != 0)
        {
            Candidate &entry = candidates[key];
            entry.target = key;
            entry.on = slot.draws.load(std::memory_order_relaxed);
        }
    }

    std::vector<Candidate> sorted;
    sorted.reserve(candidates.size());
    for (auto &item : candidates)
    {
        Candidate &entry = item.second;
        entry.difference = rate(entry.on, on_frames) -
            rate(entry.off, off_frames);
        sorted.push_back(entry);
    }

    std::sort(sorted.begin(), sorted.end(),
        [](const Candidate &a, const Candidate &b)
        {
            return std::abs(a.difference) > std::abs(b.difference);
        });

    std::ostringstream out;
    out << std::fixed << std::setprecision(1)
        << "pipelineCompare(100f):frames=" << off_frames << "/" << on_frames
        << ";draw=" << rate(g_off.draws.load(std::memory_order_relaxed), off_frames)
        << "/" << rate(g_on.draws.load(std::memory_order_relaxed), on_frames)
        << ";indexed=" << rate(g_off.indexed.load(std::memory_order_relaxed), off_frames)
        << "/" << rate(g_on.indexed.load(std::memory_order_relaxed), on_frames)
        << ";rtSets=" << rate(g_off.target_sets.load(std::memory_order_relaxed), off_frames)
        << "/" << rate(g_on.target_sets.load(std::memory_order_relaxed), on_frames)
        << ";targets:";

    const std::size_t count = (std::min)(kTop, sorted.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        const Candidate &candidate = sorted[i];
        if (i != 0)
            out << ",";
        out << std::hex << candidate.target << std::dec
            << "=" << rate(candidate.off, off_frames)
            << "/" << rate(candidate.on, on_frames);
    }
    out << ";dropped="
        << g_off.dropped.load(std::memory_order_relaxed)
        << "/" << g_on.dropped.load(std::memory_order_relaxed);
    return out.str();
}

std::string pass_status()
{
    std::ostringstream out;
    const unsigned mode = g_mode.load(std::memory_order_acquire);
    out << "passSample=" << (mode == 1 ? "off" : mode == 2 ? "on" : "paused")
        << ";frames=" << g_off.frames.load(std::memory_order_relaxed)
        << "/" << g_on.frames.load(std::memory_order_relaxed)
        << ";smallDraw=" << g_off.screen_draws.load(std::memory_order_relaxed)
        << "/" << g_on.screen_draws.load(std::memory_order_relaxed)
        << ";dropped=" << g_off.pass_dropped.load(std::memory_order_relaxed)
        << "/" << g_on.pass_dropped.load(std::memory_order_relaxed);
    return out.str();
}

std::string pass_compare()
{
    if (g_mode.load(std::memory_order_acquire) != 0)
        return "error:pause-pipeline-before-pass-compare";

    const std::uint64_t off_frames = g_off.frames.load(std::memory_order_acquire);
    const std::uint64_t on_frames = g_on.frames.load(std::memory_order_acquire);
    if (off_frames < 30 || on_frames < 30)
        return "error:pass-needs-30-frames;" + pass_status();

    std::unordered_map<std::uint64_t, PassCandidate> candidates;
    candidates.reserve(kPassSlots * 2);

    for (const auto &slot : g_off.passes)
    {
        const auto key = slot.key.load(std::memory_order_acquire);
        if (key == 0)
            continue;
        PassCandidate &pass = candidates[key];
        pass.key = key;
        pass.shader = slot.shader.load(std::memory_order_acquire);
        pass.target = slot.target.load(std::memory_order_acquire);
        pass.off = slot.draws.load(std::memory_order_relaxed);
    }

    for (const auto &slot : g_on.passes)
    {
        const auto key = slot.key.load(std::memory_order_acquire);
        if (key == 0)
            continue;
        PassCandidate &pass = candidates[key];
        pass.key = key;
        pass.shader = slot.shader.load(std::memory_order_acquire);
        pass.target = slot.target.load(std::memory_order_acquire);
        pass.on = slot.draws.load(std::memory_order_relaxed);
    }

    std::vector<PassCandidate> ordered;
    ordered.reserve(candidates.size());
    for (auto &entry : candidates)
    {
        PassCandidate &pass = entry.second;
        pass.difference = rate(pass.on, on_frames) - rate(pass.off, off_frames);
        ordered.push_back(pass);
    }

    std::sort(ordered.begin(), ordered.end(),
        [](const PassCandidate &a, const PassCandidate &b)
        {
            return std::abs(a.difference) > std::abs(b.difference);
        });

    std::ostringstream out;
    out << std::fixed << std::setprecision(1)
        << "passCompare(100f):frames=" << off_frames << "/" << on_frames
        << ";smallDraw=" << rate(g_off.screen_draws.load(std::memory_order_relaxed), off_frames)
        << "/" << rate(g_on.screen_draws.load(std::memory_order_relaxed), on_frames)
        << ";shader@target=";

    for (std::size_t i = 0; i < (std::min)(ordered.size(), kTop); ++i)
    {
        if (i != 0)
            out << ",";
        const PassCandidate &pass = ordered[i];
        out << std::hex << pass.shader << "@" << pass.target << std::dec
            << "=" << rate(pass.off, off_frames)
            << "/" << rate(pass.on, on_frames);
    }

    out << ";dropped=" << g_off.pass_dropped.load(std::memory_order_relaxed)
        << "/" << g_on.pass_dropped.load(std::memory_order_relaxed);
    return out.str();
}

std::string pass_target_info()
{
    if (g_mode.load(std::memory_order_acquire) != 0)
        return "error:pause-pipeline-before-target-info";

    const auto on_frames = g_on.frames.load(std::memory_order_acquire);
    const auto off_frames = g_off.frames.load(std::memory_order_acquire);
    if (on_frames < 30 || off_frames < 30)
        return "error:targets-need-30-frames-each";

    std::unordered_map<std::uint64_t, std::uint64_t> off_counts;
    off_counts.reserve(kPassSlots);
    for (const auto &slot : g_off.passes)
    {
        const auto key = slot.key.load(std::memory_order_acquire);
        if (key != 0)
            off_counts.emplace(key, slot.draws.load(std::memory_order_relaxed));
    }

    std::vector<PassCandidate> candidates;
    candidates.reserve(kPassSlots);
    for (const auto &slot : g_on.passes)
    {
        const auto key = slot.key.load(std::memory_order_acquire);
        if (key == 0 || off_counts.find(key) != off_counts.end())
            continue;

        PassCandidate candidate;
        candidate.key = key;
        candidate.shader = slot.shader.load(std::memory_order_acquire);
        candidate.target = slot.target.load(std::memory_order_acquire);
        candidate.on = slot.draws.load(std::memory_order_relaxed);
        if (candidate.shader == 0 || candidate.target == 0 || candidate.on == 0)
            continue;
        candidate.difference = rate(candidate.on, on_frames);
        candidates.push_back(candidate);
    }

    std::sort(candidates.begin(), candidates.end(),
        [](const PassCandidate &a, const PassCandidate &b)
        {
            if (a.difference != b.difference)
                return a.difference > b.difference;
            return a.key < b.key;
        });

    std::ostringstream out;
    out << "targets(onOnly):";
    for (std::size_t i = 0; i < (std::min)(kTop, candidates.size()); ++i)
    {
        if (i != 0)
            out << ";";
        const PassCandidate &candidate = candidates[i];
        out << (i + 1) << "=";
        bool known = false;
        const std::size_t bucket = static_cast<std::size_t>(
            ((candidate.target >> 4) ^ (candidate.target >> 19)) % kMetaSlots);
        for (std::size_t j = 0; j < kMetaSlots; ++j)
        {
            const TargetMeta &meta = g_meta[(bucket + j) % kMetaSlots];
            const auto found = meta.target.load(std::memory_order_acquire);
            if (found == candidate.target)
            {
                known = meta.ready.load(std::memory_order_acquire);
                if (known)
                {
                    out << meta.width.load(std::memory_order_relaxed) << "x"
                        << meta.height.load(std::memory_order_relaxed)
                        << ",rv=" << meta.rtv_format.load(std::memory_order_relaxed)
                        << ",tex=" << meta.texture_format.load(std::memory_order_relaxed)
                        << ",ms=" << meta.samples.load(std::memory_order_relaxed)
                        << ",res=" << std::hex
                        << meta.resource.load(std::memory_order_relaxed)
                        << std::dec;
                }
                break;
            }
            if (found == 0)
                break;
        }
        if (!known)
            out << "unknown";
        out << ",shader=" << std::hex << candidate.shader
            << ",rtv=" << candidate.target << std::dec;
    }
    return out.str();
}

std::string arm_probe(unsigned rank)
{
    if (rank < 1 || rank > 5)
        return "error:probe-rank-1-through-5";
    if (g_mode.load(std::memory_order_acquire) != 0)
        return "error:pause-pipeline-before-probe";
    const auto off_frames = g_off.frames.load(std::memory_order_acquire);
    const auto on_frames = g_on.frames.load(std::memory_order_acquire);
    if (off_frames < 30 || on_frames < 30)
        return "error:probe-needs-off-on-samples";

    std::unordered_map<std::uint64_t, std::uint64_t> off_draws;
    off_draws.reserve(kPassSlots);
    for (const auto &slot : g_off.passes)
    {
        const std::uint64_t key = slot.key.load(std::memory_order_acquire);
        if (key != 0)
            off_draws.emplace(key, slot.draws.load(std::memory_order_relaxed));
    }

    std::vector<PassCandidate> candidates;
    candidates.reserve(kPassSlots);
    for (const auto &slot : g_on.passes)
    {
        const std::uint64_t key = slot.key.load(std::memory_order_acquire);
        if (key == 0)
            continue;
        const std::uintptr_t shader = slot.shader.load(std::memory_order_acquire);
        const std::uintptr_t target = slot.target.load(std::memory_order_acquire);
        const std::uint64_t on = slot.draws.load(std::memory_order_relaxed);
        const auto off_it = off_draws.find(key);
        const std::uint64_t off = off_it == off_draws.end() ? 0 : off_it->second;

        // We only suppress candidates completely absent during NVG-off capture.
        if (shader == 0 || target == 0 || on == 0 || off != 0)
            continue;

        PassCandidate candidate;
        candidate.key = key;
        candidate.shader = shader;
        candidate.target = target;
        candidate.on = on;
        candidate.off = off;
        candidate.difference = rate(on, on_frames);
        candidates.push_back(candidate);
    }

    std::sort(candidates.begin(), candidates.end(),
        [](const PassCandidate &a, const PassCandidate &b)
        {
            if (a.difference != b.difference)
                return a.difference > b.difference;
            return a.key < b.key;
        });

    if (rank > candidates.size())
        return "error:probe-rank-unavailable;found=" +
            std::to_string(candidates.size());

    const PassCandidate &selected = candidates[rank - 1];
    g_probe_remaining.store(0, std::memory_order_release);
    g_probe_target.store(selected.target, std::memory_order_relaxed);
    g_probe_shader.store(selected.shader, std::memory_order_relaxed);
    g_probe_suppressed.store(0, std::memory_order_relaxed);
    g_probe_draws.store(0, std::memory_order_relaxed);
    g_probe_small_draws.store(0, std::memory_order_relaxed);
    g_probe_shader_hits.store(0, std::memory_order_relaxed);
    g_probe_target_hits.store(0, std::memory_order_relaxed);
    g_probe_rank.store(rank, std::memory_order_relaxed);
    g_probe_remaining.store(kProbeFrames, std::memory_order_release);

    std::ostringstream out;
    out << std::fixed << std::setprecision(1)
        << "probe=armed;rank=" << rank
        << ";frames=" << kProbeFrames
        << ";rateOn=" << selected.difference << "/100f";
    return out.str();
}

bool should_skip_draw(std::uintptr_t render_target,
    std::uintptr_t pixel_shader, std::uint32_t vertex_count) noexcept
{
    if (g_probe_remaining.load(std::memory_order_acquire) == 0)
        return false;

    g_probe_draws.fetch_add(1, std::memory_order_relaxed);
    if (vertex_count != 3 && vertex_count != 4 && vertex_count != 6)
        return false;

    g_probe_small_draws.fetch_add(1, std::memory_order_relaxed);

    const bool shader_match = pixel_shader != 0 &&
        pixel_shader == g_probe_shader.load(std::memory_order_relaxed);
    const bool target_match = render_target != 0 &&
        render_target == g_probe_target.load(std::memory_order_relaxed);

    if (shader_match)
        g_probe_shader_hits.fetch_add(1, std::memory_order_relaxed);
    if (target_match)
        g_probe_target_hits.fetch_add(1, std::memory_order_relaxed);
    if (!shader_match || !target_match)
        return false;

    g_probe_suppressed.fetch_add(1, std::memory_order_relaxed);
    return true;
}

std::string probe_status()
{
    const unsigned rank = g_probe_rank.load(std::memory_order_relaxed);
    const unsigned remaining = g_probe_remaining.load(std::memory_order_acquire);
    return std::string("probe=") +
        (rank == 0 ? "off" : remaining == 0 ? "expired" : "active") +
        ";rank=" + std::to_string(rank) +
        ";remaining=" + std::to_string(remaining) +
        ";draw=" + std::to_string(g_probe_draws.load(std::memory_order_relaxed)) +
        ";small=" + std::to_string(g_probe_small_draws.load(std::memory_order_relaxed)) +
        ";shader=" + std::to_string(g_probe_shader_hits.load(std::memory_order_relaxed)) +
        ";target=" + std::to_string(g_probe_target_hits.load(std::memory_order_relaxed)) +
        ";suppressed=" +
        std::to_string(g_probe_suppressed.load(std::memory_order_relaxed));
}

std::string disarm_probe()
{
    g_probe_remaining.store(0, std::memory_order_release);
    g_probe_rank.store(0, std::memory_order_relaxed);
    return probe_status();
}
}
