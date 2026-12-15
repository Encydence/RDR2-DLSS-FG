#pragma once

namespace rdr2mod {

// Safely initializes Streamline, MinHook, DX12 hooks, and NGX hooks outside Windows Loader Lock.
// Idempotent (protected by std::call_once).
void EnsureModRuntimeInitialized();

} // namespace rdr2mod
