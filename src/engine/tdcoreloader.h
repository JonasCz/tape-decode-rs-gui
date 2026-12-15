// Run-time selection and loading of the Rust core (rust/tdgui-core).
//
// The core ships as several shared libraries built for different CPU levels (cmake/TdguiRust.cmake):
// tdgui_core_v3 (x86-64-v3: AVX2/FMA/BMI2), tdgui_core_v2 (x86-64-v2) or, on other architectures
// or for a local `native` build, a plain tdgui_core. The application is built for the baseline CPU
// and picks the fastest one this machine can run. Calls go through the function table of the
// generated tdgui_core_dyn.h, where `td_*` are macros for the table's members.
#pragma once

#include <QString>

namespace tdcore_dyn {

// Loads the core now (a no-op once loaded). On failure returns false and says why in *error.
bool ensureLoaded(QString *error = nullptr);

// Name of the loaded flavour: "v3", "v2", or "" for the plain one; "unloaded" before ensureLoaded.
QString loadedFlavor();

// Whether this CPU (and OS) can run code built for x86-64-v3. Always false off x86-64.
bool cpuSupportsV3();

}
