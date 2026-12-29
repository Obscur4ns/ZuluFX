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
}
