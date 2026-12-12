#pragma once

#include <d3d11.h>
#include <string>
#include <cstdint>

namespace zulufx::graphics::sampling
{
    void reset() noexcept;
    void record_present() noexcept;
    void record_shader(ID3D11PixelShader *shader) noexcept;
    void record_created_shader(ID3D11PixelShader *shader) noexcept;
    std::string set_mode(const char *mode);
    std::string status();
    std::string compare();
    std::string coverage();
    std::string sample_coverage();
    std::string device_coverage();
    std::string shader_routes(std::uintptr_t hooked_target);
    std::string shader_modules(std::uintptr_t hooked_target);
}
