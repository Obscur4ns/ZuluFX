#pragma once

#include <string>

struct ID3D11DeviceContext;
struct ID3D11PixelShader;

namespace zulufx::graphics::pipeline
{
    // Called only while the observer's control mutex is held.
    // Requires the observer's MinHook instance to be initialized.
    std::string attach();
    std::string status();
    void record_shader_binding(ID3D11DeviceContext *context,
        ID3D11PixelShader *shader) noexcept;
    std::string pass_status();
    std::string pass_compare();
    std::string pass_target_info();
    std::string arm_pass_probe(unsigned rank);
    std::string pass_probe_status();
    std::string stop_pass_probe();
    void record_present() noexcept;
    std::string sample_control(const char *mode);
    std::string sample_status();
    std::string sample_compare();
    bool has_in_flight() noexcept;
    // Must be called after MH_DisableHook and callback drain.
    std::string after_disable();
}
