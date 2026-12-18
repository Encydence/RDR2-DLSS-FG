# RDR2-DLSS-FG

A native C++20 DirectX 12 mod for **Red Dead Redemption 2** that integrates **NVIDIA Streamline SDK** directly with RDR2's built-in NGX DLSS pipeline to add:

- **DLSS Frame Generation (DLSS-FG)** — 2× Frame Generation on RTX 40/50 GPUs and Multi-Frame Generation (3×–6× & Dynamic MFG) on RTX 50-series GPUs.
- **NVIDIA Reflex Low Latency (+ Boost)** & **PC Latency (PCL)** — full per-frame PCL markers (`SimulationStart/End`, `RenderSubmitStart/End`, `PresentStart/End`), offering `ON` / `ON + Boost` while Frame Generation is enabled and `OFF` / `ON` / `ON + Boost` when Frame Generation is disabled.
- **In-game OSD** — resolution- and DPI-independent (`UnitPixel`), click-through, top-right overlay displaying live **Average PC Latency (`ms`)**, **Native / Post-FG FPS**, active Frame Generation & Reflex status, smooth fade-in/out notifications, and optional pinning (`F8`).
- **Persistent Settings** — every hotkey change (`F8`–`F11`) is automatically saved to `RDR2_DLSS_FG.ini` and restored on the next launch.

> **Single-Player Only:** Do **not** use this mod in *Red Dead Online*. Modifying DXGI/NGX libraries in multiplayer may trigger anti-cheat enforcement.

---

## Requirements

### Runtime (Playing the Game)
1. **Red Dead Redemption 2** set to **DirectX 12** (Vulkan is not supported).
2. **In-game NVIDIA DLSS** enabled (any preset, e.g. Quality / Balanced / Performance / DLAA) — RDR2 exposes its native Depth and Motion Vector buffers through NGX DLSS.
3. **In-game NVIDIA Reflex disabled** in RDR2's graphics menu so it does not conflict with Streamline's `sl.reflex`.
4. **Windows 10/11 (x64)** with **Hardware-Accelerated GPU Scheduling (HAGS)** enabled (*Settings → System → Display → Graphics → Change default graphics settings*).
5. **NVIDIA GeForce RTX 40 or RTX 50 series GPU** with up-to-date Game Ready drivers.
6. **Official NVIDIA Streamline SDK runtime binaries** (not redistributed in this repository due to NVIDIA's license), downloaded from [NVIDIA-RTX/Streamline Releases](https://github.com/NVIDIA-RTX/Streamline/releases) (`bin/x64/`) and placed in `<RDR2>\streamline\`:
   - `sl.interposer.dll`
   - `sl.common.dll`
   - `sl.dlss_g.dll` *(and `nvngx_dlssg.dll` if not already supplied by driver / NVIDIA App)*
   - `sl.reflex.dll`
   - `sl.pcl.dll`

---

## Installation

### Option A — Standalone `dxgi.dll` Proxy (Recommended)
1. Download the compiled release artifact (`RDR2-DLSS-FG-win64.zip`) from GitHub Releases / Actions.
2. Extract **`dxgi.dll`**, **`RDR2_DLSS_FG.ini`**, and **`download_streamline.bat`** into your Red Dead Redemption 2 root directory (next to `RDR2.exe`).
3. Install the official NVIDIA Streamline runtime binaries into `<RDR2>\streamline\`:
   - **Automatic (1-click):** double-click **`download_streamline.bat`** — it downloads the latest official release directly from [NVIDIA-RTX/Streamline Releases](https://github.com/NVIDIA-RTX/Streamline/releases) and extracts the required `sl.*.dll` files into `<RDR2>\streamline\`.
   - **Manual:** create a `streamline\` subfolder next to `RDR2.exe` and copy `sl.interposer.dll`, `sl.common.dll`, `sl.dlss_g.dll`, `sl.reflex.dll`, and `sl.pcl.dll` from `bin/x64/` of the official Streamline release zip.
   ```text
   Red Dead Redemption 2\
   ├── RDR2.exe
   ├── dxgi.dll
   ├── RDR2_DLSS_FG.ini
   └── streamline\
       ├── sl.interposer.dll
       ├── sl.common.dll
       ├── sl.dlss_g.dll
       ├── sl.reflex.dll
       └── sl.pcl.dll
   ```
4. Launch RDR2 in **DirectX 12** with **Windowed Borderless** mode and **DLSS** enabled.

### Option B — `.asi` Plugin (If Another Mod Uses `dxgi.dll`, e.g., ReShade)
1. Install *Ultimate ASI Loader* (`version.dll` or `dinput8.dll`).
2. Copy **`RDR2_DLSS_FG.asi`**, **`RDR2_DLSS_FG.ini`**, and **`download_streamline.bat`** next to `RDR2.exe`, then run `download_streamline.bat` (or place the Streamline DLLs manually in `<RDR2>\streamline\`).

---

## In-Game Hotkeys

All hotkey changes are persisted automatically to `RDR2_DLSS_FG.ini`.

| Key | Action |
| --- | --- |
| `F8` | Pin / auto-hide the OSD |
| `F9` | Toggle DLSS Frame Generation (`ON` / `OFF`; automatically enables Reflex `ON` if Reflex was `OFF`) |
| `F10` | Cycle Frame Generation multiplier (`2×` Frame Gen → `3×`–`6×` Multi-Frame Gen, up to GPU max) |
| `F11` | Cycle Reflex mode (`ON` ↔ `ON + Boost` with FG on; `OFF` → `ON` → `ON + Boost` with FG off) |
| `F12` | Reload `RDR2_DLSS_FG.ini` live without restarting the game |

---

## Architecture

| Component | Files | Responsibility |
| --- | --- | --- |
| **DXGI Proxy & Runtime Init** | `src/hooks/dxgi_proxy.*`, `src/dllmain.cpp` | Intercepts `CreateDXGIFactory*` safely outside Windows Loader Lock with re-entrancy guards so `slInit()` executes before RAGE creates its D3D12 device. |
| **D3D12 & SwapChain Hooks** | `src/hooks/dx12_hook.*` | Hooks `D3D12CreateDevice` (filtered to NVIDIA adapters `0x10DE`), `CreateSwapChain*`, `ExecuteCommandLists`, `Present`/`Present1`, and `ResizeBuffers`; drives Streamline frame tokens, `GetCurrentBackBufferIndex()`, canonical per-frame PCL markers, Reflex Sleep at frame start, and smoothed native/post-FG FPS & PC latency sampling. |
| **NGX Interceptor & GPU Ring Buffer** | `src/hooks/ngx_interceptor.*`, `src/hooks/resource_capture.*` | Hooks `_nvngx.dll` (`NVSDK_NGX_D3D12_CreateFeature` / `EvaluateFeature`) via `NVSDK_NGX_Parameter` to capture Depth (Reversed-Z), Motion Vectors (`Pixel +, +`), Jitter, Subrect extents, and Reset flags into a 16-frame GPU ring buffer paired 1:1 with `Present` via exact `ID3D12CommandList` execution matching. |
| **Streamline Bridge** | `src/streamline/streamline_bridge.*`, `src/streamline/sl_abi_compat.h` | Dynamically loads `sl.interposer.dll` and feature plugins (`sl.dlss_g`, `sl.reflex`, `sl.pcl`), manages DLSS-FG & Reflex options, and queries `slReflexGetState` (`frameReport[64]`) for live Average PC Latency telemetry. |
| **Camera Constants Bridge** | `src/camera/camera_bridge.*` | Normalizes NGX pixel-space motion vectors to Streamline `[-1, 1]` UV space and constructs per-frame `sl::Constants`. |
| **In-game OSD & Config** | `src/ui/osd_overlay.*`, `src/core/config.*`, `src/core/hotkeys.*` | Click-through GDI+ per-pixel alpha overlay in the top-right corner with live Average PC Latency (`ms`), native/post-FG FPS display, `UnitPixel` 4K auto-scaling, smooth fade-in/out, and automatic INI persistence. |

---

## Building from Source

### Cloud Build via GitHub Actions (No Local Compiler Required)
Push to `main` (or trigger **Actions → Build RDR2-DLSS-FG → Run workflow**). The workflow automatically fetches official `NVIDIA-RTX/Streamline` headers and MinHook `v1.3.4`, compiles both `dxgi.dll` and `RDR2_DLSS_FG.asi` on `windows-latest`, and uploads `RDR2-DLSS-FG-win64.zip` under **Artifacts**.

### Local Build (Windows x64)
Requires **Visual Studio 2022/2026 Build Tools (Desktop development with C++)**, **CMake 3.24+**, and **Git**:

```powershell
.\scripts\fetch_dependencies.ps1
.\scripts\build.ps1 -Configuration Release -UseOfficialStreamlineSdk
```

Compiled binaries and config are copied to `dist\`.

---

## Recommended Settings & Diagnostics

- **G-Sync / VRR + Frame Generation:** Enable **G-Sync** + **V-Sync ON** in NVIDIA Control Panel / NVIDIA App (for `RDR2.exe`) and keep **V-Sync OFF** in the in-game menu for smooth flip-metered frame pacing without monitor flicker.
- **In-Game DLSS Sharpness:** Set RDR2's DLSS Sharpness slider to **0** to avoid post-process edge shimmering on vegetation.
- **Diagnostics:** Check `RDR2_DLSS_FG.log` next to `RDR2.exe` for Streamline initialization status, GPU feature capabilities, captured NGX frame metadata, and Reflex latency telemetry breakdowns.

---

## Roadmap

- **NVIDIA Reflex 2 (Frame Warp):** Full Reflex 2 support (`sl.latewarp`) is planned and will be added as soon as NVIDIA publicly releases the official Reflex 2 SDK headers and runtime DLLs.
