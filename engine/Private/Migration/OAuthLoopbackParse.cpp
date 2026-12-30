#include "engine/Public/Migration/OAuthLoopback.h"

#include "engine/Public/Migration/Pkce.h"

// The portable half of OAuthLoopbackListener: the request parser. The socket listener is per
// platform (Private/Platform/Win/OAuthLoopback.cpp; POSIX is a stub, the Spotify migration is
// desktop-only, ADR-0262).

namespace unsignedhx {

int OAuthLoopbackListener::ParseRequestLine(const std::string& RequestHead, const std::string& Path, std::string& OutCode, std::string& OutState,
                                            std::string& OutError) {
    OutCode.clear();
    OutState.clear();
    OutError.clear();
    const std::size_t LineEnd = RequestHead.find("\r\n");
    const std::string Line = RequestHead.substr(0, LineEnd);
    if (!Line.starts_with("GET ")) {
        return Line.empty() ? 400 : 405;
    }
    const std::size_t TargetEnd = Line.find(' ', 4);
    if (TargetEnd == std::string::npos) {
        return 400;
    }
    const std::string Target = Line.substr(4, TargetEnd - 4);
    const std::size_t Question = Target.find('?');
    if (Target.substr(0, Question) != Path) {
        return 404;
    }
    if (Question == std::string::npos) {
        return 200;
    }
    std::string Query = Target.substr(Question + 1);
    if (const std::size_t Hash = Query.find('#'); Hash != std::string::npos) {
        Query.resize(Hash);
    }
    std::size_t Start = 0;
    while (Start <= Query.size()) {
        std::size_t End = Query.find('&', Start);
        if (End == std::string::npos) {
            End = Query.size();
        }
        const std::string Pair = Query.substr(Start, End - Start);
        const std::size_t Eq = Pair.find('=');
        const std::string Name = Pkce::FormDecode(Pair.substr(0, Eq));
        const std::string Value = Eq == std::string::npos ? std::string() : Pkce::FormDecode(Pair.substr(Eq + 1));
        // First occurrence wins: a duplicated parameter can't override the one Spotify put first.
        if (Name == "code" && OutCode.empty()) {
            OutCode = Value;
        } else if (Name == "state" && OutState.empty()) {
            OutState = Value;
        } else if (Name == "error" && OutError.empty()) {
            OutError = Value;
        }
        Start = End + 1;
    }
    return 200;
}

} // namespace unsignedhx
