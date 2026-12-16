#include "reflex2/camera_bridge.h"
#include "core/config.h"
#include "core/logger.h"

#include <Windows.h>
#include <Psapi.h>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <vector>

namespace rdr2mod {

namespace {

constexpr float kPi = 3.14159265358979323846f;

struct PatternByte {
    uint8_t value = 0;
    bool wildcard = false;
};

std::vector<PatternByte> ParseAob(const std::string& pattern) {
    std::vector<PatternByte> out;
    std::istringstream iss(pattern);
    std::string tok;
    while (iss >> tok) {
        if (tok == "?" || tok == "??") {
            out.push_back({0, true});
        } else {
            out.push_back({static_cast<uint8_t>(std::strtoul(tok.c_str(), nullptr, 16)), false});
        }
    }
    return out;
}

} // namespace

CameraBridge& CameraBridge::Instance() {
    static CameraBridge instance;
    return instance;
}

void CameraBridge::InitScanner() {
    const ModConfig cfg = ConfigManager::Instance().GetSnapshot();
    if (!cfg.enableCameraMemoryScan || cfg.cameraViewProjAob.empty()) {
        LOG_INFO("RAGE camera memory scanner disabled; using analytical projection + Raw Input delta model.");
        return;
    }

    if (TryScanRDR2ViewProjMatrix(cfg.cameraViewProjAob, cfg.cameraRipOffset, cfg.cameraRipInstructionLen)) {
        LOG_INFO("RAGE camera ViewProj pointer resolved at %p.", static_cast<const void*>(scannedViewProjPtr_));
    } else {
        LOG_WARN("RAGE camera AOB pattern did not match this RDR2 build; falling back to analytical model.");
    }
}

bool CameraBridge::TryScanRDR2ViewProjMatrix(const std::string& aobPattern, int32_t ripOffset, int32_t instrLen) {
    const auto bytes = ParseAob(aobPattern);
    if (bytes.empty()) {
        return false;
    }

    HMODULE mainExe = GetModuleHandleW(nullptr);
    MODULEINFO modInfo{};
    if (!mainExe || !GetModuleInformation(GetCurrentProcess(), mainExe, &modInfo, sizeof(modInfo))) {
        return false;
    }

    const auto* base = static_cast<const uint8_t*>(modInfo.lpBaseOfDll);
    const size_t size = modInfo.SizeOfImage;
    if (size < bytes.size()) {
        return false;
    }

    for (size_t i = 0; i <= size - bytes.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < bytes.size(); ++j) {
            if (!bytes[j].wildcard && base[i + j] != bytes[j].value) {
                match = false;
                break;
            }
        }
        if (match) {
            const uint8_t* instrAddr = base + i;
            const int32_t rel = *reinterpret_cast<const int32_t*>(instrAddr + ripOffset);
            const uint8_t* targetAddr = instrAddr + instrLen + rel;
            std::lock_guard<std::mutex> lock(mutex_);
            scannedViewProjPtr_ = reinterpret_cast<const float*>(targetAddr);
            return true;
        }
    }
    return false;
}

bool CameraBridge::ReadScannedMatrix(sl::float4x4& outMat) const {
    if (!scannedViewProjPtr_) {
        return false;
    }

    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(scannedViewProjPtr_, &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT) {
        return false;
    }

    const float* p = scannedViewProjPtr_;
    for (int r = 0; r < 4; ++r) {
        outMat.row[r].x = p[r * 4 + 0];
        outMat.row[r].y = p[r * 4 + 1];
        outMat.row[r].z = p[r * 4 + 2];
        outMat.row[r].w = p[r * 4 + 3];
    }
    return true;
}

sl::float4x4 CameraBridge::Identity() {
    sl::float4x4 m{};
    m.row[0].x = 1.0f;
    m.row[1].y = 1.0f;
    m.row[2].z = 1.0f;
    m.row[3].w = 1.0f;
    return m;
}

sl::float4x4 CameraBridge::BuildPerspectiveLH(float fovYRad, float aspect, float nearZ, float farZ, bool reversedZ) {
    sl::float4x4 m{};
    const float yScale = 1.0f / std::tan(fovYRad * 0.5f);
    const float xScale = yScale / (aspect > 0.01f ? aspect : 1.7777f);

    m.row[0].x = xScale;
    m.row[1].y = yScale;
    m.row[2].w = 1.0f;

    if (reversedZ) {
        // Reversed-Z [1..0] matching RAGE / RDR2 depth buffer
        m.row[2].z = nearZ / (nearZ - farZ);
        m.row[3].z = (nearZ * farZ) / (farZ - nearZ);
    } else {
        m.row[2].z = farZ / (farZ - nearZ);
        m.row[3].z = (-nearZ * farZ) / (farZ - nearZ);
    }
    return m;
}

sl::float4x4 CameraBridge::BuildYawPitchRotation(float yawRad, float pitchRad) {
    const float cy = std::cos(yawRad);
    const float sy = std::sin(yawRad);
    const float cp = std::cos(pitchRad);
    const float sp = std::sin(pitchRad);

    sl::float4x4 m = Identity();
    m.row[0].x = cy;
    m.row[0].y = sy * sp;
    m.row[0].z = -sy * cp;

    m.row[1].x = 0.0f;
    m.row[1].y = cp;
    m.row[1].z = sp;

    m.row[2].x = sy;
    m.row[2].y = -cy * sp;
    m.row[2].z = cy * cp;
    return m;
}

sl::float4x4 CameraBridge::Multiply(const sl::float4x4& a, const sl::float4x4& b) {
    auto get = [](const sl::float4x4& m, int r, int c) -> float {
        switch (c) {
            case 0: return m.row[r].x;
            case 1: return m.row[r].y;
            case 2: return m.row[r].z;
            default: return m.row[r].w;
        }
    };
    auto set = [](sl::float4x4& m, int r, int c, float v) {
        switch (c) {
            case 0: m.row[r].x = v; break;
            case 1: m.row[r].y = v; break;
            case 2: m.row[r].z = v; break;
            default: m.row[r].w = v; break;
        }
    };

    sl::float4x4 out{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += get(a, r, k) * get(b, k, c);
            }
            set(out, r, c, sum);
        }
    }
    return out;
}

bool CameraBridge::Invert4x4(const sl::float4x4& m, sl::float4x4& outInv) {
    float a[16] = {
        m.row[0].x, m.row[0].y, m.row[0].z, m.row[0].w,
        m.row[1].x, m.row[1].y, m.row[1].z, m.row[1].w,
        m.row[2].x, m.row[2].y, m.row[2].z, m.row[2].w,
        m.row[3].x, m.row[3].y, m.row[3].z, m.row[3].w,
    };
    float inv[16]{};

    inv[0]  =  a[5]*a[10]*a[15] - a[5]*a[11]*a[14] - a[9]*a[6]*a[15] + a[9]*a[7]*a[14] + a[13]*a[6]*a[11] - a[13]*a[7]*a[10];
    inv[4]  = -a[4]*a[10]*a[15] + a[4]*a[11]*a[14] + a[8]*a[6]*a[15] - a[8]*a[7]*a[14] - a[12]*a[6]*a[11] + a[12]*a[7]*a[10];
    inv[8]  =  a[4]*a[9]*a[15]  - a[4]*a[11]*a[13] - a[8]*a[5]*a[15] + a[8]*a[7]*a[13] + a[12]*a[5]*a[11] - a[12]*a[7]*a[9];
    inv[12] = -a[4]*a[9]*a[14]  + a[4]*a[10]*a[13] + a[8]*a[5]*a[14] - a[8]*a[6]*a[13] - a[12]*a[5]*a[10] + a[12]*a[6]*a[9];
    inv[1]  = -a[1]*a[10]*a[15] + a[1]*a[11]*a[14] + a[9]*a[2]*a[15] - a[9]*a[3]*a[14] - a[13]*a[2]*a[11] + a[13]*a[3]*a[10];
    inv[5]  =  a[0]*a[10]*a[15] - a[0]*a[11]*a[14] - a[8]*a[2]*a[15] + a[8]*a[3]*a[14] + a[12]*a[2]*a[11] - a[12]*a[3]*a[10];
    inv[9]  = -a[0]*a[9]*a[15]  + a[0]*a[11]*a[13] + a[8]*a[1]*a[15] - a[8]*a[3]*a[13] - a[12]*a[1]*a[11] + a[12]*a[3]*a[9];
    inv[13] =  a[0]*a[9]*a[14]  - a[0]*a[10]*a[13] - a[8]*a[1]*a[14] + a[8]*a[2]*a[13] + a[12]*a[1]*a[10] - a[12]*a[2]*a[9];
    inv[2]  =  a[1]*a[6]*a[15]  - a[1]*a[7]*a[14]  - a[5]*a[2]*a[15] + a[5]*a[3]*a[14] + a[13]*a[2]*a[7]  - a[13]*a[3]*a[6];
    inv[6]  = -a[0]*a[6]*a[15]  + a[0]*a[7]*a[14]  + a[4]*a[2]*a[15] - a[4]*a[3]*a[14] - a[12]*a[2]*a[7]  + a[12]*a[3]*a[6];
    inv[10] =  a[0]*a[5]*a[15]  - a[0]*a[7]*a[13]  - a[4]*a[1]*a[15] + a[4]*a[3]*a[13] + a[12]*a[1]*a[7]  - a[12]*a[3]*a[5];
    inv[14] = -a[0]*a[5]*a[14]  + a[0]*a[6]*a[13]  + a[4]*a[1]*a[14] - a[4]*a[2]*a[13] - a[12]*a[1]*a[6]  + a[12]*a[2]*a[5];
    inv[3]  = -a[1]*a[6]*a[11]  + a[1]*a[7]*a[10]  + a[5]*a[2]*a[11] - a[5]*a[3]*a[10] - a[9]*a[2]*a[7]   + a[9]*a[3]*a[6];
    inv[7]  =  a[0]*a[6]*a[11]  - a[0]*a[7]*a[10]  - a[4]*a[2]*a[11] + a[4]*a[3]*a[10] + a[8]*a[2]*a[7]   - a[8]*a[3]*a[6];
    inv[11] = -a[0]*a[5]*a[11]  + a[0]*a[7]*a[9]   + a[4]*a[1]*a[11] - a[4]*a[3]*a[9]  - a[8]*a[1]*a[7]   + a[8]*a[3]*a[5];
    inv[15] =  a[0]*a[5]*a[10]  - a[0]*a[6]*a[9]   - a[4]*a[1]*a[10] + a[4]*a[2]*a[9]  + a[8]*a[1]*a[6]   - a[8]*a[2]*a[5];

    const float det = a[0]*inv[0] + a[1]*inv[4] + a[2]*inv[8] + a[3]*inv[12];
    if (std::fabs(det) < 1e-8f) {
        return false;
    }

    const float invDet = 1.0f / det;
    for (int r = 0; r < 4; ++r) {
        outInv.row[r].x = inv[r * 4 + 0] * invDet;
        outInv.row[r].y = inv[r * 4 + 1] * invDet;
        outInv.row[r].z = inv[r * 4 + 2] * invDet;
        outInv.row[r].w = inv[r * 4 + 3] * invDet;
    }
    return true;
}

void CameraBridge::BuildFrameData(
    const FrameResources& res,
    const RawMouseSnapshot& mouse,
    uint32_t width,
    uint32_t height,
    sl::Constants& outConstants,
    sl::LatewarpOptions& outLatewarp) {
    const ModConfig cfg = ConfigManager::Instance().GetSnapshot();
    const float aspect = (width > 0 && height > 0) ? (static_cast<float>(width) / static_cast<float>(height)) : (16.0f / 9.0f);
    const float fovYRad = cfg.verticalFovDegrees * (kPi / 180.0f);
    const bool depthInv = res.validThisFrame ? res.depthInverted : cfg.depthInverted;

    sl::float4x4 viewToClip = BuildPerspectiveLH(fovYRad, aspect, cfg.nearPlane, cfg.farPlane, depthInv);
    sl::float4x4 clipToView = Identity();
    Invert4x4(viewToClip, clipToView);

    // Compute delta rotation from latest sub-frame raw mouse movement for Reflex 2 Frame Warp
    const float deltaYaw = static_cast<float>(mouse.deltaX) * cfg.mouseSensitivityRadPerCount;
    const float deltaPitch = static_cast<float>(mouse.deltaY) * cfg.mouseSensitivityRadPerCount;
    const sl::float4x4 deltaRot = BuildYawPitchRotation(deltaYaw, deltaPitch);

    // If RAGE ViewProj scanner resolved a live matrix, compute exact clip-to-prev-clip reprojection
    sl::float4x4 clipToPrevClip = Identity();
    sl::float4x4 prevClipToClip = Identity();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        sl::float4x4 liveViewProj{};
        if (ReadScannedMatrix(liveViewProj)) {
            sl::float4x4 invLive{};
            if (hasPrevMatrix_ && Invert4x4(liveViewProj, invLive)) {
                clipToPrevClip = Multiply(invLive, prevViewProj_);
                Invert4x4(clipToPrevClip, prevClipToClip);
            }
            prevViewProj_ = liveViewProj;
            hasPrevMatrix_ = true;
        }
        // When no exact RAGE camera matrix is scanned, keep clipToPrevClip = Identity rather than
        // injecting an uncalibrated mouse-delta matrix: RDR2's motion vectors already include full
        // camera motion (cameraMotionIncluded = eTrue), and aiming changes FOV + sensitivity.
    }

    // Convert NGX MV.Scale to Streamline normalized [-1, 1] UV-space mvecScale
    // according to the active MVScalePreset (live-switchable via F7):
    const uint32_t mvNormW = res.renderWidth  > 0 ? res.renderWidth  : (res.mvecWidth  > 0 ? res.mvecWidth  : width);
    const uint32_t mvNormH = res.renderHeight > 0 ? res.renderHeight : (res.mvecHeight > 0 ? res.mvecHeight : height);
    const float basePxX = (mvNormW > 0) ? (res.mvScaleX / static_cast<float>(mvNormW)) : res.mvScaleX;
    const float basePxY = (mvNormH > 0) ? (res.mvScaleY / static_cast<float>(mvNormH)) : res.mvScaleY;

    float slMvScaleX = basePxX;
    float slMvScaleY = basePxY;
    switch (cfg.mvScalePreset) {
        case MvScalePreset::PixelPosPos: slMvScaleX =  basePxX; slMvScaleY =  basePxY; break;
        case MvScalePreset::PixelNegNeg: slMvScaleX = -basePxX; slMvScaleY = -basePxY; break;
        case MvScalePreset::PixelPosNeg: slMvScaleX =  basePxX; slMvScaleY = -basePxY; break;
        case MvScalePreset::PixelNegPos: slMvScaleX = -basePxX; slMvScaleY =  basePxY; break;
        case MvScalePreset::UvPosPos:    slMvScaleX =  1.0f;    slMvScaleY =  1.0f;    break;
        case MvScalePreset::UvNegNeg:    slMvScaleX = -1.0f;    slMvScaleY = -1.0f;    break;
    }
    slMvScaleX *= cfg.mvScaleMultiplierX;
    slMvScaleY *= cfg.mvScaleMultiplierY;

    outConstants = sl::Constants{};
    outConstants.cameraViewToClip = viewToClip;
    outConstants.clipToCameraView = clipToView;
    outConstants.clipToLensClip = Identity();
    outConstants.clipToPrevClip = clipToPrevClip;
    outConstants.prevClipToClip = prevClipToClip;

    outConstants.jitterOffset = {res.jitterX, res.jitterY};
    outConstants.mvecScale = {slMvScaleX, slMvScaleY};
    outConstants.cameraPinholeOffset = {0.0f, 0.0f};
    outConstants.cameraPos   = {0.0f, 0.0f, 0.0f};
    outConstants.cameraUp    = {0.0f, 1.0f, 0.0f};
    outConstants.cameraRight = {1.0f, 0.0f, 0.0f};
    outConstants.cameraFwd   = {0.0f, 0.0f, 1.0f};
    outConstants.cameraNear = cfg.nearPlane;
    outConstants.cameraFar = cfg.farPlane;
    outConstants.cameraFOV = fovYRad;
    outConstants.cameraAspectRatio = aspect;
    outConstants.depthInverted = depthInv ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    outConstants.cameraMotionIncluded = sl::Boolean::eTrue;
    outConstants.motionVectors3D = sl::Boolean::eFalse;
    outConstants.reset = res.reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    outConstants.orthographicProjection = sl::Boolean::eFalse;
    outConstants.motionVectorsDilated = res.mvLowRes ? sl::Boolean::eFalse : sl::Boolean::eTrue;
    outConstants.motionVectorsJittered = res.mvJittered ? sl::Boolean::eTrue : sl::Boolean::eFalse;

    // Populate Reflex 2 Latewarp sub-frame warped camera matrices
    const sl::float4x4 warpedViewToClip = Multiply(deltaRot, viewToClip);
    sl::float4x4 warpedClipToView = clipToView;
    Invert4x4(warpedViewToClip, warpedClipToView);

    outLatewarp = sl::LatewarpOptions{};
    outLatewarp.updatedViewToClip = warpedViewToClip;
    outLatewarp.updatedClipToView = warpedClipToView;
    outLatewarp.mouseDeltaCounts = {static_cast<float>(mouse.deltaX), static_cast<float>(mouse.deltaY)};
    outLatewarp.inputTimestampQpc = mouse.latestQpcTimestamp;
}

} // namespace rdr2mod
