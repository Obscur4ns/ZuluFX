#pragma once

#include <d3d11.h>
#include <cstddef>
#include <cstdint>
#include <string>

namespace zulufx::graphics::identity
{
    // Call only before hooks are enabled.
    void reset() noexcept;

    // Record bytecode provided at CreatePixelShader; never modify it.
    void record_created(
        const void *bytecode, std::size_t length, ID3D11PixelShader *shader) noexcept;

    // Zero means this object was not observed being created.
    std::uint64_t hash_for(ID3D11PixelShader *shader) noexcept;

    // Forget a temporary probe shader before its COM object is released.
    void forget(ID3D11PixelShader *shader) noexcept;

    std::string status();
}
