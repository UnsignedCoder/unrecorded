#include "engine/Public/Library/SearchEngine.h"

#include "engine/Private/Library/Utf8procFold.h"

// POSIX half of SearchEngine::Normalise (ADR-0251): utf8proc (NFKD, the Windows path's
// combining-mark ranges dropped, lower-casing), because the NDK's ICU C API needs API 31 and the
// minimum is 30 (ADR-0260). Windows: Platform/Win/SearchNormalise.cpp; the two are compared by
// SearchFoldParityTests.

namespace unsignedhx {

std::string SearchEngine::Normalise(const std::string_view Text) { return SearchFold::FoldWithUtf8proc(Text); }

} // namespace unsignedhx
