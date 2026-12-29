// ZuluFX Native Core - ArmA extension bridge (protocol v1).
// Graphics observation is opt-in; normal ZuluFX startup remains unchanged.

#include "dxgi_observer.hpp"
#include "engine_graphics.hpp"
#include "shader_sampling.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string>

namespace
{
    constexpr char kVersion[] = "0.6.7";
    constexpr char kProtocol[] = "1";

    void write_response(char *output, unsigned int output_size, const char *message) noexcept
    {
        if (output == nullptr || output_size == 0)
            return;

        const std::size_t max_length = static_cast<std::size_t>(output_size - 1);
        const std::size_t length = std::min(std::strlen(message), max_length);

        if (length != 0)
            std::memcpy(output, message, length);

        output[length] = '\0';
    }
}

extern "C" __declspec(dllexport)
void __stdcall RVExtensionVersion(char *output, unsigned int output_size) noexcept
{
    write_response(output, output_size, kVersion);
}

extern "C" __declspec(dllexport)
void __stdcall RVExtension(char *output, unsigned int output_size, const char *command) noexcept
{
    if (command == nullptr)
    {
        write_response(output, output_size, "error:null-command");
        return;
    }

    if (std::strcmp(command, "ping") == 0)
        write_response(output, output_size, "pong");
    else if (std::strcmp(command, "version") == 0)
        write_response(output, output_size, kVersion);
    else if (std::strcmp(command, "protocol") == 0)
        write_response(output, output_size, kProtocol);
    else if (std::strcmp(command, "status") == 0)
        write_response(output, output_size, "bridge-ready;renderer=not-implemented");
    else if (std::strcmp(command, "pipeline-probe-1") == 0 ||
             std::strcmp(command, "pipeline-probe-2") == 0 ||
             std::strcmp(command, "pipeline-probe-3") == 0 ||
             std::strcmp(command, "pipeline-probe-4") == 0 ||
             std::strcmp(command, "pipeline-probe-5") == 0 ||
             std::strcmp(command, "pipeline-probe-off") == 0 ||
             std::strcmp(command, "pipeline-probe-status") == 0 ||
             std::strcmp(command, "pipeline-pass-targets") == 0 ||
             std::strcmp(command, "pipeline-pass-status") == 0 ||
             std::strcmp(command, "pipeline-pass-compare") == 0 ||
             std::strcmp(command, "pipeline-off") == 0 ||
             std::strcmp(command, "pipeline-on") == 0 ||
             std::strcmp(command, "pipeline-pause") == 0 ||
             std::strcmp(command, "pipeline-sample-status") == 0 ||
             std::strcmp(command, "pipeline-compare") == 0 ||
             std::strcmp(command, "pipeline-attach") == 0 ||
             std::strcmp(command, "pipeline-status") == 0 ||
             std::strcmp(command, "engine-graphics") == 0 ||
             std::strcmp(command, "engine-identity") == 0 ||
             std::strcmp(command, "observer-start") == 0 ||
             std::strcmp(command, "observer-stop") == 0 ||
             std::strcmp(command, "observer-status") == 0 ||
             std::strcmp(command, "sample-off") == 0 ||
             std::strcmp(command, "sample-on") == 0 ||
             std::strcmp(command, "sample-pause") == 0 ||
             std::strcmp(command, "sample-status") == 0 ||
             std::strcmp(command, "sample-compare") == 0 ||
             std::strcmp(command, "shader-status") == 0 ||
             std::strcmp(command, "shader-probe") == 0 ||
             std::strcmp(command, "shader-coverage") == 0 ||
             std::strcmp(command, "sample-coverage") == 0 ||
             std::strcmp(command, "shader-devices") == 0 ||
             std::strcmp(command, "shader-routes") == 0 ||
             std::strcmp(command, "shader-modules") == 0 ||
             std::strcmp(command, "observer-attach-game") == 0 ||
             std::strcmp(command, "shader-probe-game") == 0)
    {
        try
        {
            std::string response;

            if (std::strncmp(command, "pipeline-probe-", 15) == 0 &&
                std::strlen(command) == 16 && command[15] >= '1' &&
                command[15] <= '5')
                response = zulufx::graphics::pipeline_probe_arm(
                    static_cast<unsigned>(command[15] - '0'));
            else if (std::strcmp(command, "pipeline-probe-off") == 0)
                response = zulufx::graphics::pipeline_probe_off();
            else if (std::strcmp(command, "pipeline-probe-status") == 0)
                response = zulufx::graphics::pipeline_probe_status();
            else if (std::strcmp(command, "pipeline-pass-targets") == 0)
                response = zulufx::graphics::pipeline_pass_targets();
            else if (std::strcmp(command, "pipeline-pass-status") == 0)
                response = zulufx::graphics::pipeline_pass_status();
            else if (std::strcmp(command, "pipeline-pass-compare") == 0)
                response = zulufx::graphics::pipeline_pass_compare();
            else if (std::strcmp(command, "pipeline-off") == 0)
                response = zulufx::graphics::pipeline_sample_control("off");
            else if (std::strcmp(command, "pipeline-on") == 0)
                response = zulufx::graphics::pipeline_sample_control("on");
            else if (std::strcmp(command, "pipeline-pause") == 0)
                response = zulufx::graphics::pipeline_sample_control("pause");
            else if (std::strcmp(command, "pipeline-sample-status") == 0)
                response = zulufx::graphics::pipeline_sample_status();
            else if (std::strcmp(command, "pipeline-compare") == 0)
                response = zulufx::graphics::pipeline_sample_compare();
            else if (std::strcmp(command, "pipeline-attach") == 0)
                response = zulufx::graphics::attach_engine_pipeline();
            else if (std::strcmp(command, "pipeline-status") == 0)
                response = zulufx::graphics::engine_pipeline_status();
            else if (std::strcmp(command, "engine-graphics") == 0)
                response = zulufx::graphics::engine::status(
                    zulufx::graphics::engine::snapshot(),
                    zulufx::graphics::sampling::borrowed_game_device());
            else if (std::strcmp(command, "engine-identity") == 0)
                response = zulufx::graphics::engine::identity_status(
                    zulufx::graphics::sampling::borrowed_game_device());
            else if (std::strcmp(command, "observer-start") == 0)
                response = zulufx::graphics::start_observer();
            else if (std::strcmp(command, "observer-attach-game") == 0)
                response = zulufx::graphics::attach_game_creation();
            else if (std::strcmp(command, "observer-stop") == 0)
                response = zulufx::graphics::stop_observer();
            else if (std::strcmp(command, "observer-status") == 0)
                response = zulufx::graphics::observer_status();
            else if (std::strcmp(command, "sample-off") == 0)
                response = zulufx::graphics::sample_control("off");
            else if (std::strcmp(command, "sample-on") == 0)
                response = zulufx::graphics::sample_control("on");
            else if (std::strcmp(command, "sample-pause") == 0)
                response = zulufx::graphics::sample_control("pause");
            else if (std::strcmp(command, "sample-status") == 0)
                response = zulufx::graphics::sample_status();
            else if (std::strcmp(command, "sample-compare") == 0)
                response = zulufx::graphics::sample_compare();
            else if (std::strcmp(command, "shader-status") == 0)
                response = zulufx::graphics::shader_status();
            else if (std::strcmp(command, "shader-probe") == 0)
                response = zulufx::graphics::probe_shader_creation();
            else if (std::strcmp(command, "shader-probe-game") == 0)
                response = zulufx::graphics::probe_shader_creation(true);
            else if (std::strcmp(command, "shader-coverage") == 0)
                response = zulufx::graphics::shader_coverage();
            else if (std::strcmp(command, "sample-coverage") == 0)
                response = zulufx::graphics::sample_coverage();
            else if (std::strcmp(command, "shader-devices") == 0)
                response = zulufx::graphics::shader_devices();
            else if (std::strcmp(command, "shader-routes") == 0)
                response = zulufx::graphics::shader_routes();
            else
                response = zulufx::graphics::shader_modules();

            write_response(output, output_size, response.c_str());
        }
        catch (...)
        {
            write_response(output, output_size, "error:observer-exception");
        }
    }
    else
        write_response(output, output_size, "error:unknown-command");
}
