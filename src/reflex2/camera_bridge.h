#pragma once

#include "streamline/streamline_bridge.h"

#include <cstdint>

namespace rdr2mod {

// Constructs Streamline sl::Constants (camera projection, inverse projection, jitter,
// normalized motion vector scale, and reversed-Z depth flags) for DLSS Frame Generation.
class CameraBridge {
public:
    static CameraBridge& Instance();

    void BuildFrameConstants(
        const FrameResources& res,
        uint32_t width,
        uint32_t height,
        sl::Constants& outConstants) const;

private:
    CameraBridge() = default;

    static sl::float4x4 Identity();
    static sl::float4x4 BuildPerspectiveLH(float fovYRad, float aspect, float nearZ, float farZ, bool reversedZ);
    static bool Invert4x4(const sl::float4x4& m, sl::float4x4& outInv);
};

} // namespace rdr2mod
