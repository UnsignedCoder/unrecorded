// Structural check on Engine::Impl (ADR-0235): members are destroyed in reverse order, and the
// TaskPool's destructor is what joins the pool's threads. A member declared after the pool is
// destroyed while pool tasks may still run and read it (ResolveIdentity read DefaultAccountKey
// and RememberedIdentity, declared after the pool, during shutdown). No runtime test can make
// that race show reliably, so this reads the source: the pool must be Impl's last data member.
#include <gtest/gtest.h>

#include <fstream>
#include <regex>
#include <sstream>
#include <string>

namespace {
    std::string ReadEngineSource() {
        std::ifstream In(std::string(YTM_ENGINE_SOURCE_DIR) + "/Private/Api/Engine.cpp", std::ios::binary);
        std::stringstream Text;
        Text << In.rdbuf();
        return Text.str();
    }

    /** The body of `struct Engine::Impl { ... };` (it ends at the first line that is exactly "};"). */
    std::string ImplBody(const std::string& Source) {
        const std::size_t Start = Source.find("struct Engine::Impl {");
        if (Start == std::string::npos) {
            return {};
        }
        std::size_t End = Source.find("\n};", Start);
        return End == std::string::npos ? std::string() : Source.substr(Start, End - Start);
    }
} // namespace

TEST(EngineLayout, TheTaskPoolIsTheLastDataMemberOfEngineImpl) {
    const std::string Body = ImplBody(ReadEngineSource());
    ASSERT_FALSE(Body.empty()) << "Engine.cpp not found or Engine::Impl moved; update this test";
    const std::size_t Pool = Body.find("\n    TaskPool Pool");
    ASSERT_NE(Pool, std::string::npos) << "Impl no longer owns `TaskPool Pool`; update this test";

    // After the pool, only member functions, types, comments and blank lines may follow. A data
    // member at Impl's indentation is a line ending in ';' that isn't inside a function body:
    // track the brace depth relative to Impl's members.
    std::istringstream After(Body.substr(Pool + 1));
    std::string Line;
    std::getline(After, Line); // the pool itself
    int Depth = 0;
    int LineNo = 0;
    const std::regex DataMember(R"(^    [A-Za-z_][\w:<>,\s\*&]*[\s\*&]\w+\s*(\{[^}]*\}|=[^;]*)?;\s*(//.*)?\r?$)");
    while (std::getline(After, Line)) {
        ++LineNo;
        if (Depth == 0 && !Line.starts_with("    //") && !Line.starts_with("    /*") && !Line.starts_with("     *") &&
            !Line.starts_with("    using ") && !Line.starts_with("    return") && std::regex_match(Line, DataMember)) {
            ADD_FAILURE() << "data member declared after the TaskPool (destroyed before the pool joins): " << Line;
        }
        for (const char C : Line) {
            Depth += C == '{' ? 1 : C == '}' ? -1 : 0;
        }
    }
    EXPECT_GT(LineNo, 0);
}
