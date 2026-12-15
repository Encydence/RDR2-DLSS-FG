#pragma once

namespace rdr2mod {

// Safely initializes Streamline, MinHook, DX12 hooks, and NGX hooks outside Windows Loader Lock.
// Idempotent (protected by std::call_once) and re-entrancy safe.
void EnsureModRuntimeInitialized();

// True while EnsureModRuntimeInitialized() is currently executing on the calling thread
// (e.g., when slInit() internally calls CreateDXGIFactory1).
bool IsModInitializingOnCurrentThread();

} // namespace rdr2mod
