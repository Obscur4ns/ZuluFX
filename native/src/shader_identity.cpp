// Record fingerprints of pixel shaders created while the observer is active.
// ID3D11PixelShader does not expose its original bytecode for later retrieval.

#include "shader_identity.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

namespace zulufx::graphics::identity
{
namespace
{
    std::mutex g_mutex;
    std::unordered_map<std::uintptr_t, std::uint64_t> g_hashes;
    std::atomic<std::uint64_t> g_created{0};
    std::atomic<std::uint64_t> g_untracked{0};

    std::uint64_t fnv1a64(const void *data, std::size_t length) noexcept
    {
        constexpr std::uint64_t kOffset = 14695981039346656037ULL;
        constexpr std::uint64_t kPrime = 1099511628211ULL;
        const auto *bytes = static_cast<const unsigned char *>(data);

        std::uint64_t value = kOffset;
        for (std::size_t i = 0; i < length; ++i)
        {
            value ^= bytes[i];
            value *= kPrime;
        }
        return value;
    }
}

void reset() noexcept
{
    // Hook callbacks must be stopped when this is called.
    std::lock_guard<std::mutex> lock(g_mutex);
    g_hashes.clear();
    g_created.store(0, std::memory_order_relaxed);
    g_untracked.store(0, std::memory_order_relaxed);
}

void record_created(
    const void *bytecode, std::size_t length, ID3D11PixelShader *shader) noexcept
{
    if (shader == nullptr || bytecode == nullptr || length == 0)
        return;

    g_created.fetch_add(1, std::memory_order_relaxed);

    // Avoid spending unreasonable CPU time fingerprinting malformed bytecode.
    constexpr std::size_t kMaxFingerprintBytes = 16 * 1024 * 1024;
    if (length > kMaxFingerprintBytes)
    {
        g_untracked.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    const std::uint64_t hash = fnv1a64(bytecode, length);

    try
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_hashes[reinterpret_cast<std::uintptr_t>(shader)] = hash;
    }
    catch (...)
    {
        g_untracked.fetch_add(1, std::memory_order_relaxed);
    }
}

std::uint64_t hash_for(ID3D11PixelShader *shader) noexcept
{
    if (shader == nullptr)
        return 0;

    std::lock_guard<std::mutex> lock(g_mutex);
    const auto entry = g_hashes.find(reinterpret_cast<std::uintptr_t>(shader));
    return entry != g_hashes.end() ? entry->second : 0;
}

void forget(ID3D11PixelShader *shader) noexcept
{
    if (shader == nullptr)
        return;

    std::lock_guard<std::mutex> lock(g_mutex);
    g_hashes.erase(reinterpret_cast<std::uintptr_t>(shader));
}

std::string status()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return "created=" +
        std::to_string(g_created.load(std::memory_order_relaxed)) +
        ";mapped=" + std::to_string(g_hashes.size()) +
        ";untracked=" + std::to_string(g_untracked.load(std::memory_order_relaxed));
}
}
