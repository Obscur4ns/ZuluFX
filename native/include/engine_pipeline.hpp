#pragma once

#include <string>

namespace zulufx::graphics::pipeline
{
    // Called only while the observer's control mutex is held.
    // Requires the observer's MinHook instance to be initialized.
    std::string attach();
    std::string status();
    bool has_in_flight() noexcept;
    // Must be called after MH_DisableHook and callback drain.
    void after_disable() noexcept;
}
