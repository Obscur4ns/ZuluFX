// ZuluFX Native Core - ArmA extension bridge (protocol v1).
// This initial implementation has no graphics hooks or engine-side effects.

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace
{
    constexpr char kVersion[] = "0.1.0";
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
    else
        write_response(output, output_size, "error:unknown-command");
}
