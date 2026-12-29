#pragma once

#include <string>

namespace zulufx::graphics
{
    std::string start_observer();
    std::string attach_game_creation();
    std::string stop_observer();
    std::string observer_status();
    std::string attach_engine_pipeline();
    std::string engine_pipeline_status();
    std::string pipeline_sample_control(const char *mode);
    std::string pipeline_sample_status();
    std::string pipeline_sample_compare();
    std::string pipeline_pass_status();
    std::string pipeline_pass_compare();
    std::string pipeline_pass_targets();
    std::string pipeline_probe_arm(unsigned rank);
    std::string pipeline_probe_status();
    std::string pipeline_probe_off();

    std::string sample_control(const char *mode);
    std::string sample_status();
    std::string sample_compare();
    std::string shader_status();
    std::string shader_coverage();
    std::string shader_devices();
    std::string shader_routes();
    std::string shader_modules();
    std::string sample_coverage();
    std::string probe_shader_creation(bool on_game_device = false);
}
