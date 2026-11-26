#include "engine/Public/InnerTube/Parsers/Nav.h"

#include <charconv>
#include <mutex>
#include <set>

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx::Nav {

const nlohmann::json* Find(const nlohmann::json& Root, const std::initializer_list<Step> Path) {
    const nlohmann::json* Node = &Root;
    for (const Step& S : Path) {
        if (const auto* Key = std::get_if<std::string_view>(&S)) {
            if (!Node->is_object()) {
                return nullptr;
            }
            const auto It = Node->find(*Key);
            if (It == Node->end()) {
                return nullptr;
            }
            Node = &*It;
        } else {
            const int Index = std::get<int>(S);
            if (!Node->is_array() || Node->empty()) {
                return nullptr;
            }
            const auto Size = static_cast<int>(Node->size());
            const int Resolved = Index < 0 ? Size + Index : Index;
            if (Resolved < 0 || Resolved >= Size) {
                return nullptr;
            }
            Node = &(*Node)[static_cast<std::size_t>(Resolved)];
        }
    }
    return Node;
}

std::string String(const nlohmann::json& Root, const std::initializer_list<Step> Path, std::string Default) {
    const nlohmann::json* Node = Find(Root, Path);
    return (Node && Node->is_string()) ? Node->get<std::string>() : std::move(Default);
}

std::string Text(const nlohmann::json* Node) {
    if (!Node || !Node->is_object()) {
        return {};
    }
    if (const auto Simple = Node->find("simpleText"); Simple != Node->end() && Simple->is_string()) {
        return Simple->get<std::string>();
    }
    std::string Out;
    if (const auto Runs = Node->find("runs"); Runs != Node->end() && Runs->is_array()) {
        for (const auto& Run : *Runs) {
            if (const auto T = Run.find("text"); T != Run.end() && T->is_string()) {
                Out += T->get<std::string>();
            }
        }
    }
    return Out;
}

std::string BestThumbnail(const nlohmann::json* Node) {
    if (!Node) {
        return {};
    }
    // Thumbnails appear under several wrappers depending on the renderer.
    for (const auto& Path : {std::initializer_list<Step>{"thumbnails"},
                             std::initializer_list<Step>{"musicThumbnailRenderer", "thumbnail", "thumbnails"},
                             std::initializer_list<Step>{"thumbnail", "thumbnails"},
                             std::initializer_list<Step>{"croppedSquareThumbnailRenderer", "thumbnail", "thumbnails"},
                             std::initializer_list<Step>{"thumbnail", "musicThumbnailRenderer", "thumbnail", "thumbnails"}}) {
        if (const nlohmann::json* List = Find(*Node, Path); List && List->is_array() && !List->empty()) {
            // Pick the widest; YTM usually orders ascending but don't rely on it.
            const nlohmann::json* Best = nullptr;
            int BestWidth = -1;
            for (const auto& Thumb : *List) {
                const int Width = Thumb.value("width", 0);
                if (Thumb.contains("url") && Width >= BestWidth) {
                    Best = &Thumb;
                    BestWidth = Width;
                }
            }
            if (Best) {
                return Best->value("url", "");
            }
        }
    }
    return {};
}

std::string_view RendererName(const nlohmann::json& Wrapper) {
    if (Wrapper.is_object() && !Wrapper.empty()) {
        for (const auto& [Key, Value] : Wrapper.items()) {
            if (Key.ends_with("Renderer") || Key.ends_with("ViewModel")) {
                // items() keys are owned by the json object, so the view stays valid while Wrapper lives
                return Wrapper.find(Key).key();
            }
        }
    }
    return {};
}

void ReportDrift(const std::string_view Where, const std::string_view Detail) {
    static std::mutex Mutex;
    static std::set<std::string, std::less<>> Reported;
    std::scoped_lock Lock(Mutex);
    if (Reported.size() < 512 && Reported.insert(std::string(Where)).second) {
        YTM_LOG(LogParserDrift, Warning, "Expected field missing at {}{}{}", Where, Detail.empty() ? "" : ": ", Detail);
    }
}

int ParseDuration(const std::string_view Label) {
    int Total = 0;
    int Part = 0;
    bool bAny = false;
    for (const char Character : Label) {
        if (Character >= '0' && Character <= '9') {
            Part = Part * 10 + (Character - '0');
            bAny = true;
        } else if (Character == ':') {
            Total = Total * 60 + Part;
            Part = 0;
        } else if (Character != ' ') {
            return 0;
        }
    }
    return bAny ? Total * 60 + Part : 0;
}

} // namespace unsignedhx::Nav
