#pragma once

#include <cstdint>
#include <string>

namespace zulufx::graphics::pipeline::capture
{
    // Reset only before enabling pipeline hooks.
    void reset() noexcept;
    void record_present() noexcept;
    void record_target() noexcept;
    void record_draw(std::uintptr_t render_target, bool indexed) noexcept;
    void record_screen_pass(std::uintptr_t render_target,
        std::uintptr_t pixel_shader, std::uint32_t vertex_count) noexcept;
    std::string set_mode(const char *mode);
    std::string status();
    std::string compare();
    std::string pass_status();
    std::string pass_compare();
    bool target_meta_needed(std::uintptr_t target) noexcept;
    void record_target_meta(std::uintptr_t target, std::uintptr_t resource,
        std::uint32_t width, std::uint32_t height, std::uint32_t rtv_format,
        std::uint32_t texture_format, std::uint32_t sample_count) noexcept;
    std::string pass_target_info();
    std::string arm_probe(unsigned rank);
    std::string probe_status();
    std::string disarm_probe();
    bool should_skip_draw(std::uintptr_t render_target,
        std::uintptr_t pixel_shader, std::uint32_t vertex_count) noexcept;
}
