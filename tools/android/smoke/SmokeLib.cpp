// ytm_android_smoke_lib: a shared library the smoke binary links, so adb-run.ps1 has a .so of
// ours to push next to libc++_shared.so.

#include <string>

namespace unsignedhx::smoke {

/** Returns 42 through a libc++ type, so the library needs libc++_shared.so as well. */
__attribute__((visibility("default"))) int Answer() {
    const std::string Text = "42";
    return std::stoi(Text);
}

} // namespace unsignedhx::smoke
