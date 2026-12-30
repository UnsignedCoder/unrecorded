// ytm-android-smoke: the test binary for tools/android/adb-run.ps1 (ROADMAP 14.0.5).
// Usage: ytm-android-smoke [--exit N] [args...]. Prints its ABI, its arguments and a value from
// its shared library to stdout, one line to stderr, and exits with N (default 0).

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace unsignedhx::smoke {
int Answer();
} // namespace unsignedhx::smoke

namespace {

/** The ABI this binary was compiled for, as Android names it. */
constexpr std::string_view CompiledAbi() {
#if defined(__x86_64__)
    return "x86_64";
#elif defined(__aarch64__)
    return "arm64-v8a";
#else
    return "unknown";
#endif
}

} // namespace

/** Prints what adb-run.ps1's self-test checks, then exits with the code asked for. */
int main(int Argc, char* Argv[]) {
    int ExitCode = 0;
    std::cout << "smoke: abi=" << CompiledAbi() << '\n';
    std::cout << "smoke: lib says " << unsignedhx::smoke::Answer() << '\n';
    for (int Index = 1; Index < Argc; ++Index) {
        const std::string_view Arg = Argv[Index];
        std::cout << "smoke: argv[" << Index << "]=" << Arg << '\n';
        if (Arg == "--exit" && Index + 1 < Argc) {
            ExitCode = std::atoi(Argv[Index + 1]);
        }
    }
    std::cerr << "smoke: stderr line\n";
    std::cout << "smoke: exit " << ExitCode << std::endl;
    return ExitCode;
}
