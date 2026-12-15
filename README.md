# RDR2 DLSS Frame Generation & NVIDIA Reflex 2 Mod

Mod w języku C++20 dla **Red Dead Redemption 2 (DirectX 12)**, integrujący **NVIDIA Streamline SDK** w celu dodania obsługi:
- **DLSS Frame Generation (DLSS-G)** — 2× FG (RTX 40/50) oraz Multi-Frame Generation 3×/4×/Dynamic (RTX 50),
- **NVIDIA Reflex 1 (Low Latency / Low Latency + Boost)** oraz znaczników **PC Latency (PCL)**,
- **NVIDIA Reflex 2 (Frame Warp / `sl.latewarp`)** z przechwytywaniem surowego wejścia myszy (`WM_INPUT`) i predykcją rotacji kamery tuż przed `Present`,
- **HUD-less Capture** — automatycznego przechwytywania bufora koloru bezpośrednio z wyjścia natywnego DLSS RDR2 (przed renderowaniem HUD-u), co eliminuje artefakty ghostingu na minimapie i celowniku.

---

## Architektura moda

| Moduł | Pliki | Zadanie |
| --- | --- | --- |
| **Proxy DXGI / Loader** | `src/hooks/dxgi_proxy.*`, `src/dllmain.cpp` | Przechwytuje `CreateDXGIFactory*` przed inicjalizacją RAGE (bez ryzyka Loader Lock w `DllMain`) i przekazuje interfejsy do Streamline. Projekt buduje zarówno samodzielny `dxgi.dll`, jak i wtyczkę `RDR2_DLSSG_Reflex2.asi`. |
| **Hooki DX12 / SwapChain** | `src/hooks/dx12_hook.*` | Hookuje `D3D12CreateDevice`, `CreateSwapChainForHwnd`, `ExecuteCommandLists`, `Present`/`Present1` oraz `ResizeBuffers`, sterując tokenami klatek i znacznikami PCL. |
| **Interceptor NGX** | `src/hooks/ngx_interceptor.*`, `src/hooks/resource_capture.*` | Hookuje `NVSDK_NGX_D3D12_CreateFeature` i `NVSDK_NGX_D3D12_EvaluateFeature` w `_nvngx.dll`. Odczytuje natywne zasoby RDR2 (`Depth`, `MotionVectors`, `Output`, `Jitter`, `MV.Scale`, `Reset`) i wykonuje bezpieczne kopie tekstur na GPU (`CopyResource`), aby silnik RAGE nie nadpisał ich przed `Present`. |
| **Mostek Streamline & Reflex 2** | `src/streamline/streamline_bridge.*`, `src/streamline/sl_abi_compat.h` | Dynamicznie ładuje `sl.interposer.dll` oraz wtyczki `sl.dlss_g`, `sl.reflex`, `sl.pcl`, `sl.latewarp`, obsługując politykę współistnienia DLSS-G ↔ Reflex 2 (`PreferFrameGen`, `PreferReflex2`, `ForceBoth`). |
| **Reflex 2 Input & Camera** | `src/reflex2/raw_input_hook.*`, `src/reflex2/camera_bridge.*` | Próbkuje `WM_INPUT` z czasem QPC do samego `Present`, emituje `eInputSample` i wylicza zaktualizowane macierze kamery dla Frame Warp (analitycznie lub z opcjonalnego skanera AOB macierzy ViewProjection silnika RAGE). |
| **Konfiguracja i skróty** | `src/core/config.*`, `src/core/hotkeys.*`, `src/core/logger.*` | Obsługa `RDR2_DLSSG_Reflex2.ini`, przeładowanie konfiguracji w locie (`F12`) oraz log diagnostyczny `RDR2_DLSSG_Reflex2.log`. |

---

## Wymagania systemowe i programowe

### Do gry (runtime)
1. **Red Dead Redemption 2** skonfigurowane na **DirectX 12** (nie Vulkan) z włączonym w ustawieniach gry **NVIDIA DLSS** (dowolny tryb: Quality / Balanced / Performance / DLAA — wymagane, aby gra generowała wektory ruchu i bufor głębi przez NGX).
2. **Windows 10/11 (x64)** z włączonym **Hardware-Accelerated GPU Scheduling (HAGS)** w *Ustawienia → System → Ekran → Grafika → Zmień domyślne ustawienia grafiki*.
3. Karta graficzna **NVIDIA GeForce RTX serii 40 lub 50** z aktualnymi sterownikami Game Ready (dla DLSS-G / MFG i Reflex 2).
4. **Oficjalne biblioteki NVIDIA Streamline SDK** (nie są redystrybuowane w tym repozytorium ze względu na licencję NVIDIA) umieszczone w folderze `<RDR2>\streamline\`:
   - `sl.interposer.dll`
   - `sl.common.dll`
   - `sl.dlss_g.dll` + `nvngx_dlssg.dll`
   - `sl.reflex.dll`
   - `sl.pcl.dll`
   - `sl.latewarp.dll` + `nvngx_latewarp.dll` *(dla Reflex 2 Frame Warp — dostępne w SDK Reflex 2 / nowszych wydaniach Streamline)*

### Do kompilacji ze źródeł
- **Visual Studio 2022** (lub Build Tools 2022) z pakietem *Desktop development with C++* (MSVC x64 + Windows 10/11 SDK)
- **CMake 3.24+**
- **Git** (do automatycznego pobrania MinHook oraz opcjonalnie oficjalnych nagłówków `NVIDIA-RTX/Streamline`)

---

## Kompilacja

1. *(Zalecane)* Pobierz oficjalne nagłówki NVIDIA Streamline SDK, aby gwarantować 100% zgodność ABI z wersją `sl.interposer.dll`, której używasz:
   ```powershell
   .\scripts\fetch_dependencies.ps1
   ```
2. Zbuduj moda (`dxgi.dll` oraz `RDR2_DLSSG_Reflex2.asi`):
   ```powershell
   # Z oficjalnymi nagłówkami Streamline SDK (zalecane):
   .\scripts\build.ps1 -Configuration Release -UseOfficialStreamlineSdk

   # Lub z wbudowaną warstwą nagłówków zgodną z ABI Streamline 2.7+:
   .\scripts\build.ps1 -Configuration Release
   ```
3. Gotowe pliki zostaną skopiowane do folderu `dist\`.

---

## Instalacja w Red Dead Redemption 2

### Wariant A — Proxy `dxgi.dll` (zalecany)
1. Skopiuj z `dist\` do głównego katalogu gry (obok `RDR2.exe`):
   - `dxgi.dll`
   - `RDR2_DLSSG_Reflex2.ini`
2. Utwórz katalog `<RDR2>\streamline\` i skopiuj do niego pliki DLL ze Streamline / Reflex 2 SDK.
3. Uruchom grę w trybie **DirectX 12** z włączonym **DLSS** w ustawieniach graficznych.

### Wariant B — Wtyczka `.asi` (jeśli używasz już innego `dxgi.dll`, np. ReShade)
1. Zainstaluj *Ultimate ASI Loader* (`version.dll` lub `dinput8.dll`).
2. Skopiuj `RDR2_DLSSG_Reflex2.asi` oraz `RDR2_DLSSG_Reflex2.ini` obok `RDR2.exe`, a pliki Streamline do `<RDR2>\streamline\`.

---

## Skróty klawiszowe w grze

| Klawisz | Działanie |
| --- | --- |
| `F9` | Włącz / wyłącz DLSS Frame Generation |
| `F10` | Zmień mnożnik DLSS-G (`2×` → `3×` → `4×`, zależnie od GPU) |
| `F11` | Przełącz tryb Reflex (`Off` → `Reflex 1` → `Reflex 1 + Boost` → `Reflex 2 Frame Warp`) |
| `F12` | Przeładuj `RDR2_DLSSG_Reflex2.ini` bez restartu gry |

---

## Ważne uwagi techniczne i ograniczenia

- **Współistnienie DLSS-G i Reflex 2 Frame Warp:** W aktualnych wydaniach NVIDIA Streamline wtyczki `sl.dlss_g` oraz `sl.latewarp` mają ograniczenia jednoczesnego działania zależne od wersji sterownika i SDK. Domyślna polityka `CoexistencePolicy=0 (PreferFrameGen)` automatycznie używa Reflex 1 + Boost podczas aktywnego DLSS-G i przełącza się na Reflex 2 Frame Warp po wyłączeniu Frame Generation (`F9`). Można to zmienić w pliku INI (`PreferReflex2` lub `ForceBoth`).
- **Brak wsparcia dla Red Dead Online:** Nie uruchamiaj moda w trybie wieloosobowym *Red Dead Online* — modyfikacja biblioteki DXGI / NGX może zostać wykryta przez system anty-cheat. Używaj wyłącznie w trybie fabularnym (Single Player).
- **Kalibracja Reflex 2 dla konkretnego builda gry:** Domyślny model predykcji kamery działa w oparciu o `WM_INPUT` i parametry FOV/czułości z pliku INI. Aby uzyskać pełną zgodność translacyjno-rotacyjną dla konkretnej wersji `RDR2.exe` (Steam / Rockstar / Epic), możesz uzupełnić sekcję `[CameraScanner]` w `RDR2_DLSSG_Reflex2.ini` o sygnaturę AOB macierzy ViewProjection silnika RAGE.
- **Diagnostyka:** Po uruchomieniu gry sprawdź plik `RDR2_DLSSG_Reflex2.log` obok `RDR2.exe` — zawiera on status załadowania `sl.interposer.dll`, wykryte funkcje (`dlss_g`, `reflex`, `pcl`, `latewarp`), stan HAGS oraz potwierdzenie podpięcia do `_nvngx.dll`.
