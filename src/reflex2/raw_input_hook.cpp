#include "reflex2/raw_input_hook.h"
#include "core/logger.h"
#include "streamline/streamline_bridge.h"

#include <vector>

namespace rdr2mod {

RawInputHook& RawInputHook::Instance() {
    static RawInputHook instance;
    return instance;
}

void RawInputHook::AttachToWindow(HWND hwnd) {
    if (!hwnd) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (attachedHwnd_ == hwnd) {
        return;
    }

    if (attachedHwnd_ && origWndProc_) {
        SetWindowLongPtrW(attachedHwnd_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(origWndProc_));
        attachedHwnd_ = nullptr;
        origWndProc_ = nullptr;
    }

    origWndProc_ = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&SubclassWndProc)));
    if (origWndProc_) {
        attachedHwnd_ = hwnd;
        LOG_INFO("Attached Raw Input / PCL input sampler to RDR2 window (HWND=%p).", hwnd);
    } else {
        LOG_WARN("Failed to subclass RDR2 window for WM_INPUT capture (error=%lu).", GetLastError());
    }
}

void RawInputHook::Detach() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (attachedHwnd_ && origWndProc_) {
        SetWindowLongPtrW(attachedHwnd_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(origWndProc_));
    }
    attachedHwnd_ = nullptr;
    origWndProc_ = nullptr;
}

LRESULT CALLBACK RawInputHook::SubclassWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto& self = Instance();

    if (msg == WM_INPUT) {
        self.ProcessRawInput(reinterpret_cast<HRAWINPUT>(lParam));
    }

    WNDPROC orig = self.origWndProc_;
    return orig ? CallWindowProcW(orig, hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

void RawInputHook::ProcessRawInput(HRAWINPUT rawInputHandle) {
    UINT size = 0;
    if (GetRawInputData(rawInputHandle, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) != 0 || size == 0) {
        return;
    }

    BYTE stackBuf[128]{};
    std::vector<BYTE> heapBuf;
    BYTE* ptr = stackBuf;
    if (size > sizeof(stackBuf)) {
        heapBuf.resize(size);
        ptr = heapBuf.data();
    }

    if (GetRawInputData(rawInputHandle, RID_INPUT, ptr, &size, sizeof(RAWINPUTHEADER)) != size) {
        return;
    }

    const auto* raw = reinterpret_cast<const RAWINPUT*>(ptr);
    if (raw->header.dwType == RIM_TYPEMOUSE) {
        const LONG dx = raw->data.mouse.lLastX;
        const LONG dy = raw->data.mouse.lLastY;
        if (dx != 0 || dy != 0) {
            accumX_.fetch_add(static_cast<int32_t>(dx), std::memory_order_relaxed);
            accumY_.fetch_add(static_cast<int32_t>(dy), std::memory_order_relaxed);

            LARGE_INTEGER qpc{};
            QueryPerformanceCounter(&qpc);
            lastQpc_.store(static_cast<uint64_t>(qpc.QuadPart), std::memory_order_relaxed);
            fresh_.store(true, std::memory_order_release);

            StreamlineBridge::Instance().MarkInputSample();
        }
    }
}

RawMouseSnapshot RawInputHook::ConsumeSnapshot() {
    RawMouseSnapshot snap{};
    snap.deltaX = accumX_.exchange(0, std::memory_order_acq_rel);
    snap.deltaY = accumY_.exchange(0, std::memory_order_acq_rel);
    snap.latestQpcTimestamp = lastQpc_.load(std::memory_order_acquire);
    snap.hasFreshInput = fresh_.exchange(false, std::memory_order_acq_rel);
    return snap;
}

} // namespace rdr2mod
