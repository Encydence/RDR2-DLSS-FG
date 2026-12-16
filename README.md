# RDR2 DLSS Frame Generation & NVIDIA Reflex 2 Mod

A native C++20 DirectX 12 mod for **Red Dead Redemption 2** that integrates **NVIDIA Streamline SDK** directly with RDR2's built-in NGX DLSS pipeline to add:

- **DLSS Frame Generation (DLSS-G)** — 2× Frame Generation on RTX 40/50 GPUs and Multi-Frame Generation (3×–6× & Dynamic MFG) on RTX 50-series GPUs.
- **NVIDIA Reflex Low Latency (+ Boost)** & **PC Latency (PCL)** frame markers (`SimulationStart`, `RenderSubmit`, `Present`, `InputSample`).
- **NVIDIA Reflex 2 (Frame Warp / `sl.latewarp`) readiness** — Raw Input (`WM_INPUT`) sub-frame sampling, version-matched `sl.latewarp.dll` loading, and configurable DLSS-G ↔ Reflex 2 coexistence policies.
- **Minimal Monochrome OSD** — resolution-aware (1080p → 4K+), click-through, top-right status overlay with smooth fade-in/out and optional pinning (`F8`).
- **Persistent Settings** — every hotkey change is automatically saved to `RDR2_DLSSG_Reflex2.ini` and restored on the next session.

> **Single-Player Only:** Do **not** use this mod in *Red Dead Online*. Modifying DXGI/NGX libraries in multiplayer may trigger anti-cheat enforcement.

---

## Requirements

### Runtime (Playing the Game)
1. **Red Dead Redemption 2** set to **DirectX 12** (Vulkan is not supported).
2. **In-game NVIDIA DLSS** enabled (any preset, e.g. Quality / Balanced / DLAA) — RDR2 exposes its native Depth and Motion Vector buffers through NGX DLSS.
3. **In-game NVIDIA Reflex disabled** in RDR2's graphics menu so it does not conflict with Streamline's `sl.reflex`.
4. **Windows 10/11 (x64)** with **Hardware-Accelerated GPU Scheduling (HAGS)** enabled (*Settings → System → Display → Graphics → Change default graphics settings*).
5. **NVIDIA GeForce RTX 40 or RTX 50 series GPU** with up-to-date Game Ready drivers.
6. **Official NVIDIA Streamline SDK runtime binaries** (not redistributed in this repository due to NVIDIA's license), downloaded from [NVIDIA-RTX/Streamline Releases](https://github.com/NVIDIA-RTX/Streamline/releases) (`bin/x64/`) and placed in `<RDR2>\streamline\`:
   - `sl.interposer.dll`
   - `sl.common.dll`
   - `sl.dlss_g.dll` *(and `nvngx_dlssg.dll` if not already supplied by driver/NVIDIA App)*
   - `sl.reflex.dll`
   - `sl.pcl.dll`
   - *(Optional for Reflex 2 Frame Warp)* `sl.latewarp.dll` + `nvngx_latewarp.dll` — **must match the exact major.minor version** of `sl.interposer.dll` / `sl.common.dll`.

---

## Installation

### Option A — Standalone `dxgi.dll` Proxy (Recommended)
1. Download the compiled release artifact (`RDR2-DLSSG-Reflex2-win64.zip`) from GitHub Actions / Releases.
2. Extract **`dxgi.dll`** and **`RDR2_DLSSG_Reflex2.ini`** into your Red Dead Redemption 2 root directory (next to `RDR2.exe`).
3. Create a **`streamline\`** subfolder next to `RDR2.exe` and copy the NVIDIA Streamline `sl.*.dll` files into it:
   ```text
   Red Dead Redemption 2\
   ├── RDR2.exe
   ├── dxgi.dll
   ├── RDR2_DLSSG_Reflex2.ini
   └── streamline\
       ├── sl.interposer.dll
       ├── sl.common.dll
       ├── sl.dlss_g.dll
       ├── sl.reflex.dll
       ├── sl.pcl.dll
       └── (optional, matching version) sl.latewarp.dll / nvngx_latewarp.dll
   ```
4. Launch RDR2 in **DirectX 12** with **Windowed Borderless** mode and **DLSS** enabled.

### Option B — `.asi` Plugin (If Another Mod Uses `dxgi.dll`, e.g., ReShade)
1. Install *Ultimate ASI Loader* (`version.dll` or `dinput8.dll`).
2. Copy **`RDR2_DLSSG_Reflex2.asi`** and **`RDR2_DLSSG_Reflex2.ini`** next to `RDR2.exe`, and place the Streamline DLLs in `<RDR2>\streamline\`.

---

## In-Game Hotkeys

All hotkey changes are persisted automatically to `RDR2_DLSSG_Reflex2.ini`.

| Key | Action |
| --- | --- |
| `F8` | Pin / auto-hide the minimal monochrome OSD |
| `F9` | Toggle DLSS Frame Generation (`ON` / `OFF`) |
| `F10` | Cycle Frame Generation multiplier (`2×` → `3×` → `4×` → up to GPU max) |
| `F11` | Cycle Reflex mode (`Off` → `Reflex 1` → `Reflex 1 + Boost` → `Reflex 2 Frame Warp`) |
| `F12` | Reload `RDR2_DLSSG_Reflex2.ini` live without restarting the game |

---

## Architecture

| Component | Files | Responsibility |
| --- | --- | --- |
| **DXGI Proxy & Runtime Init** | `src/hooks/dxgi_proxy.*`, `src/dllmain.cpp` | Intercepts `CreateDXGIFactory*` safely outside Windows Loader Lock with re-entrancy guards so `slInit()` executes before RAGE creates its D3D12 device. |
| **D3D12 & SwapChain Hooks** | `src/hooks/dx12_hook.*` | Hooks `D3D12CreateDevice` (filtered to NVIDIA adapters `0x10DE`), `CreateSwapChain*`, `ExecuteCommandLists`, `Present`/`Present1`, and `ResizeBuffers`; drives Streamline frame tokens, `GetCurrentBackBufferIndex()`, and Reflex Sleep at frame start. |
| **NGX Interceptor & GPU Ring Buffer** | `src/hooks/ngx_interceptor.*`, `src/hooks/resource_capture.*` | Hooks `_nvngx.dll` (`NVSDK_NGX_D3D12_CreateFeature` / `EvaluateFeature`) via `NVSDK_NGX_Parameter` to capture Depth (Reversed-Z), Motion Vectors (`Pixel +, +`), Jitter, Subrect extents, and Reset flags into an 8-frame GPU ring buffer paired 1:1 with `Present` via a thread-safe FIFO queue. |
| **Streamline & Reflex 2 Bridge** | `src/streamline/streamline_bridge.*`, `src/streamline/sl_abi_compat.h` | Dynamically loads `sl.interposer.dll` and feature plugins (`sl.dlss_g`, `sl.reflex`, `sl.pcl`, version-checked `sl.latewarp`). |
| **Reflex 2 Input & Camera Bridge** | `src/reflex2/raw_input_hook.*`, `src/reflex2/camera_bridge.*` | Samples `WM_INPUT` mouse deltas with QPC timestamps, throttles `INPUT_SAMPLE` markers to once per frame, normalizes NGX pixel-space MVs to Streamline `[-1, 1]` UV space, and supports optional RAGE ViewProjection AOB scanning. |
| **Minimal Monochrome OSD & Config** | `src/ui/osd_overlay.*`, `src/core/config.*`, `src/core/hotkeys.*` | Click-through GDI+ per-pixel alpha overlay in the top-right corner with 4K auto-scaling, smooth fade-in/out, and automatic INI persistence. |

---

## Building from Source

### Cloud Build via GitHub Actions (No Local Compiler Required)
Push to `main` (or trigger **Actions → Build RDR2 DLSS-G + Reflex 2 Mod → Run workflow**). The workflow automatically fetches official `NVIDIA-RTX/Streamline` headers and MinHook `v1.3.4`, compiles both `dxgi.dll` and `RDR2_DLSSG_Reflex2.asi` on `windows-latest`, and uploads `RDR2-DLSSG-Reflex2-win64.zip` under **Artifacts**.

### Local Build (Windows x64)
Requires **Visual Studio 2022/2026 Build Tools (Desktop development with C++)**, **CMake 3.24+**, and **Git**:

```powershell
.\scripts\fetch_dependencies.ps1
.\scripts\build.ps1 -Configuration Release -UseOfficialStreamlineSdk
```

Compiled binaries and config are copied to `dist\`.

---

## Recommended Settings & Troubleshooting

- **G-Sync / VRR + Frame Generation:** Enable **G-Sync** + **V-Sync ON** in NVIDIA Control Panel / NVIDIA App (for `RDR2.exe`) and keep **V-Sync OFF** in the in-game menu for smooth flip-metered frame pacing without monitor flicker.
- **In-Game DLSS Sharpness:** Set RDR2's DLSS Sharpness slider to **0** to avoid post-process edge shimmering on vegetation.
- **Diagnostics:** Check `RDR2_DLSSG_Reflex2.log` next to `RDR2.exe` for Streamline initialization status, GPU feature capabilities, and captured NGX frame metadata.
- **Reflex 2 (`sl.latewarp`) Status:** Full Reflex 2 Frame Warp requires (1) version-matched `sl.latewarp.dll` + `nvngx_latewarp.dll`, (2) the official `sl_latewarp.h` SDK ABI header when publicly released by NVIDIA, and (3) a verified RAGE camera matrix AOB signature in `[CameraScanner]` for your specific `RDR2.exe` build. Without matching `sl.latewarp.dll`, the mod automatically falls back to **Reflex 1 + Boost**.
