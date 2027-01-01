#include "engine/Public/Stream/CipherSolver.h"

#include <algorithm>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Stream/JsSandbox.h"

namespace unsignedhx {

namespace {
    /**
     * Glue that runs inside the sandbox after the solver. The preprocessed player is kept in a global so each
     * Solve() only sends the challenges, not 2.7 MB of player code.
     */
    constexpr const char* Glue = R"js(
var __ytmPlayer = null;
function ytmPrepare(player) {
    var r = jsc({type: "player", player: player, requests: [], output_preprocessed: true});
    __ytmPlayer = r.preprocessed_player;
    return __ytmPlayer;
}
function ytmAdopt(preprocessed) { __ytmPlayer = preprocessed; return "ok"; }
function ytmSolve(requests) {
    if (__ytmPlayer === null) { throw "no player prepared"; }
    return JSON.stringify(jsc({type: "preprocessed", preprocessed_player: __ytmPlayer, requests: JSON.parse(requests)}));
}
)js";

    Result<std::string> ReadText(const std::filesystem::path& Path) {
        std::ifstream In(Path, std::ios::binary);
        if (!In) {
            return MakeError(ErrorCode::NotFound, "missing " + FsNoThrow::ToUtf8(Path.filename()));
        }
        std::ostringstream Out;
        Out << In.rdbuf();
        return Out.str();
    }
} // namespace

bool CipherSolver::IsValidPlayerId(const std::string_view Id) {
    if (Id.empty() || Id.size() > 32) {
        return false;
    }
    return std::ranges::all_of(Id, [](const char C) {
        return (C >= '0' && C <= '9') || (C >= 'A' && C <= 'Z') || (C >= 'a' && C <= 'z') || C == '_' || C == '-';
    });
}

CipherSolver::CipherSolver(JsSandbox& InSandbox, std::filesystem::path InSolverDir, std::filesystem::path InCacheDir)
    : Sandbox(InSandbox), SolverDir(std::move(InSolverDir)), CacheDir(std::move(InCacheDir)) {}

std::filesystem::path CipherSolver::DefaultSolverDir() {
    return JsSandbox::DefaultExePath().parent_path() / "ejs";
}

Result<void> CipherSolver::LoadSolverLocked() {
    // Fresh context: whatever an older player defined is gone before the solver loads.
    if (Result<void> R = Sandbox.Reset(); !R) {
        return R;
    }
    for (const auto& [Name, Expected] : {std::pair{"lib.min.js", LibSha256}, std::pair{"core.min.js", CoreSha256}}) {
        Result<std::string> Text = ReadText(SolverDir / Name);
        if (!Text) {
            return std::unexpected(Text.error());
        }
        if (Hash::ToHex(Hash::Sha256(*Text)) != Expected) {
            YTM_LOG(LogStream, Error, "Solver file {} failed its SHA-256 check; refusing to load it", Name);
            return MakeError(ErrorCode::CryptoError, std::string(Name) + " does not match the vetted hash");
        }
        if (Result<void> R = Sandbox.Load(*Text, std::chrono::milliseconds(5000)); !R) {
            return R;
        }
        // core.min.js binds these at load time, so they must exist before it runs.
        if (std::string_view(Name) == "lib.min.js") {
            if (Result<void> R = Sandbox.Load("var meriyah = lib.meriyah, astring = lib.astring;"); !R) {
                return R;
            }
        }
    }
    return Sandbox.Load(Glue);
}

Result<void> CipherSolver::PreparePlayer(const std::string& PlayerId, const std::string& BaseJs) {
    std::scoped_lock Lock(Mutex);
    if (!IsValidPlayerId(PlayerId)) {
        return MakeError(ErrorCode::InvalidArgument, "bad player id");
    }
    if (PlayerId == LoadedPlayerId) {
        return {};
    }
    LoadedPlayerId.clear();
    Result<void> Adopted = AdoptCachedLocked(PlayerId);
    if (Adopted) {
        return {};
    }
    if (Adopted.error().Code != ErrorCode::NotFound) {
        return Adopted;
    }
    const std::filesystem::path CacheFile = CacheDir.empty() ? std::filesystem::path() : CacheDir / (PlayerId + ".pp.js");
    if (BaseJs.empty()) {
        return MakeError(ErrorCode::NotFound, "player not cached and no base.js given");
    }
    // Parsing 2.7 MB of base.js in QuickJS takes a few seconds; it happens once per player.
    const auto Start = std::chrono::steady_clock::now();
    Result<std::string> Preprocessed = Sandbox.Call("ytmPrepare", {BaseJs}, std::chrono::milliseconds(30'000));
    if (!Preprocessed) {
        YTM_LOG(LogStream, Error, "Cipher solver could not process player {}: {}", PlayerId, Preprocessed.error().ToString());
        return std::unexpected(Preprocessed.error());
    }
    YTM_LOG(LogStream, Info, "Cipher solver ready for player {} ({} ms preprocessing)", PlayerId,
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Start).count());
    if (!CacheFile.empty()) {
        std::error_code Ec;
        std::filesystem::create_directories(CacheDir, Ec);
        // Durable, link-safe replace (SafeFs rules, M0-10). A failed write only costs a re-prepare.
        if (Result<void> Written = WriteFileAtomic(CacheFile, std::span(reinterpret_cast<const std::uint8_t*>(Preprocessed->data()), Preprocessed->size()));
            !Written) {
            YTM_LOG(LogStream, Warning, "Couldn't cache the prepared player: {}", Written.error().ToString());
        }
    }
    LoadedPlayerId = PlayerId;
    PreparedBox = Sandbox.CurrentBox();
    return {};
}

Result<void> CipherSolver::AdoptCachedLocked(const std::string& PlayerId) {
    if (Result<void> R = LoadSolverLocked(); !R) {
        return R;
    }
    if (CacheDir.empty()) {
        return MakeError(ErrorCode::NotFound, "no player cache");
    }
    Result<std::string> Cached = ReadText(CacheDir / (PlayerId + ".pp.js"));
    if (!Cached || Cached->empty() || !Sandbox.Call("ytmAdopt", {*Cached}, std::chrono::milliseconds(2000))) {
        return MakeError(ErrorCode::NotFound, "player not cached");
    }
    LoadedPlayerId = PlayerId;
    PreparedBox = Sandbox.CurrentBox();
    YTM_LOG(LogStream, Info, "Cipher solver ready for player {} (cached preprocessing)", PlayerId);
    return {};
}

Result<void> CipherSolver::ReadoptLocked() {
    const std::string PlayerId = LoadedPlayerId;
    LoadedPlayerId.clear();
    YTM_LOG(LogStream, Debug, "JS sandbox was replaced; loading player {} again", PlayerId);
    if (Result<void> R = AdoptCachedLocked(PlayerId); !R) {
        // Not cached (or no cache): the next PreparePlayer starts over from base.js.
        return MakeError(ErrorCode::InvalidState, "the JS sandbox restarted and player " + PlayerId + " must be prepared again: " + R.error().Message);
    }
    return {};
}

bool CipherSolver::IsPrepared(const std::string& PlayerId) const {
    std::scoped_lock Lock(Mutex);
    return !PlayerId.empty() && PlayerId == LoadedPlayerId;
}

void CipherSolver::DropPreparedLocked() {
    if (!CacheDir.empty() && IsValidPlayerId(LoadedPlayerId)) {
        std::error_code Ec;
        std::filesystem::remove(CacheDir / (LoadedPlayerId + ".pp.js"), Ec);
    }
    LoadedPlayerId.clear();
}

Result<CipherSolver::Solutions> CipherSolver::Solve(const std::vector<std::string>& SigChallenges, const std::vector<std::string>& NChallenges) {
    std::scoped_lock Lock(Mutex);
    if (LoadedPlayerId.empty()) {
        return MakeError(ErrorCode::InvalidState, "no player prepared");
    }
    nlohmann::json Requests = nlohmann::json::array();
    if (!SigChallenges.empty()) {
        Requests.push_back({{"type", "sig"}, {"challenges", SigChallenges}});
    }
    if (!NChallenges.empty()) {
        Requests.push_back({{"type", "n"}, {"challenges", NChallenges}});
    }
    Solutions Out;
    if (Requests.empty()) {
        return Out;
    }
    // Code loaded into a box dies with it: a replaced box gets the solver and player back first.
    if (Sandbox.CurrentBox() != PreparedBox) {
        if (Result<void> Back = ReadoptLocked(); !Back) {
            return std::unexpected(Back.error());
        }
    }
    const std::uint64_t Box = PreparedBox;
    Result<std::string> Reply = Sandbox.Call("ytmSolve", {Requests.dump()}, std::chrono::milliseconds(10'000));
    if (!Reply && Sandbox.CurrentBox() != Box && Sandbox.CurrentBox() != 0) {
        // The box had died since the last call and this one started a fresh, empty box: once more.
        if (Result<void> Back = ReadoptLocked(); !Back) {
            return std::unexpected(Back.error());
        }
        Reply = Sandbox.Call("ytmSolve", {Requests.dump()}, std::chrono::milliseconds(10'000));
    }
    if (!Reply) {
        return std::unexpected(Reply.error());
    }
    // The reply came out of the sandbox, where the player's own code runs and can redefine
    // anything (JSON, ytmSolve): parse it like hostile input. Every field is type-checked
    // (nlohmann's value()/at() throw on surprises, and /EHsc + no catch = process exit), and
    // every requested challenge must be answered, not just the right number of them.
    const auto Malformed = [&](const std::string& Why) -> Result<Solutions> {
        YTM_LOG(LogStream, Warning, "Solver reply rejected ({}); dropping prepared player {}", Why, LoadedPlayerId);
        DropPreparedLocked(); // a poisoned or stale cache must not crash-loop us: re-preprocess next time
        return MakeError(ErrorCode::ParseError, "malformed solver reply: " + Why);
    };
    Result<nlohmann::json> Json = ParseJson(*Reply, JsonLimits{.MaxDepth = 8, .MaxBytes = 4 * 1024 * 1024});
    if (!Json || !Json->is_object()) {
        return Malformed("not an object");
    }
    const auto ResponsesIt = Json->find("responses");
    if (ResponsesIt == Json->end() || !ResponsesIt->is_array() || ResponsesIt->size() < Requests.size()) {
        return Malformed("responses missing");
    }
    for (std::size_t I = 0; I < Requests.size(); ++I) {
        const nlohmann::json& Response = (*ResponsesIt)[I];
        const std::string Type = Requests[I]["type"].get<std::string>();
        if (!Response.is_object()) {
            return Malformed("response is not an object");
        }
        const auto TypeIt = Response.find("type");
        const auto DataIt = Response.find("data");
        if (TypeIt == Response.end() || !TypeIt->is_string() || TypeIt->get<std::string>() != "result" || DataIt == Response.end() ||
            !DataIt->is_object()) {
            const auto ErrorIt = Response.find("error");
            YTM_LOG(LogStream, Warning, "Solver failed {} challenge: {}", Type,
                    ErrorIt != Response.end() && ErrorIt->is_string() ? ErrorIt->get<std::string>().substr(0, 300) : std::string("?"));
            return MakeError(ErrorCode::ParseError, "solver could not solve " + Type);
        }
        auto& Target = Type == "sig" ? Out.Sig : Out.N;
        for (const std::string& Challenge : Type == "sig" ? SigChallenges : NChallenges) {
            const auto Answer = DataIt->find(Challenge);
            if (Answer == DataIt->end() || !Answer->is_string()) {
                return Malformed("a " + Type + " challenge was not answered");
            }
            Target[Challenge] = Answer->get<std::string>();
        }
    }
    return Out;
}

} // namespace unsignedhx
