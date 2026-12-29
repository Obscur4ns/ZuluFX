#pragma once

#include <string>

namespace zulufx::graphics::pipeline
{
    // Called only while the observer's control mutex is held.
    // Requires the observer's MinHook instance to be initialized.
    std::string attach();
    std::string status();
    void record_present() noexcept;
    std::string sample_control(const char *mode);
    std::string sample_status();
    std::string sample_compare();
    bool has_in_flight() noexcept;
    // Must be called after MH_DisableHook and callback drain.
    std::string after_disable();
}
