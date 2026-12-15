#pragma once

#include "reflex2/raw_input_hook.h"
#include "streamline/streamline_bridge.h"

#include <cstdint>
#include <mutex>
#include <string>

namespace rdr2mod {

// Constructs Streamline sl::Constants (camera projection, inverse projection, reprojection)
// and sl::LatewarpOptions (sub-frame warped camera matrix from latest Raw Input deltas).
// Optionally resolves RAGE engine's live ViewProjection matrix via configurable AOB scan.
class CameraBridge {
public:
    static CameraBridge& Instance();

    void InitScanner();

    void BuildFrameData(
        const FrameResources& res,
        const RawMouseSnapshot& mouse,
        uint32_t width,
        uint32_t height,
        sl::Constants& outConstants,
        sl::LatewarpOptions& outLatewarp);

private:
    CameraBridge() = default;

    bool TryScanRDR2ViewProjMatrix(const std::string& aobPattern, int32_t ripOffset, int32_t instrLen);
    bool ReadScannedMatrix(sl::float4x4& outMat) const;

    static sl::float4x4 Identity();
    static sl::float4x4 BuildPerspectiveLH(float fovYRad, float aspect, float nearZ, float farZ, bool reversedZ);
    static sl::float4x4 BuildYawPitchRotation(float yawRad, float pitchRad);
    static sl::float4x4 Multiply(const sl::float4x4& a, const sl::float4x4& b);
    static bool Invert4x4(const sl::float4x4& m, sl::float4x4& outInv);

    std::mutex mutex_;
    const float* scannedViewProjPtr_ = nullptr;
    bool hasPrevMatrix_ = false;
    sl::float4x4 prevViewProj_{};
};

} // namespace rdr2mod
