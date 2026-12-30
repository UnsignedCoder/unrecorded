#include "engine/Public/Library/SearchEngine.h"

// POSIX half of SearchEngine::Normalise (ADR-0251). INTERIM (14.1.4): ASCII lower-casing only;
// other bytes pass through, so "Beyoncé" does not yet match "beyonce" on Android. The full
// fold (NFKD, marks dropped, case folding) will use utf8proc (`utf8proc_map` with
// COMPAT | DECOMPOSE | CASEFOLD | STRIPMARK) once it passes the dependency gate; the NDK's
// ICU C API needs API 31 and the minimum is 30 (ADR-0260).

namespace unsignedhx {

std::string SearchEngine::Normalise(const std::string_view Text) {
    std::string Out(Text);
    for (char& C : Out) {
        if (C >= 'A' && C <= 'Z') {
            C = static_cast<char>(C - 'A' + 'a');
        }
    }
    return Out;
}

} // namespace unsignedhx
