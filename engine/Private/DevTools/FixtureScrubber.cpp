#include "engine/Public/DevTools/FixtureScrubber.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/Logger.h"

namespace unsignedhx {

namespace {
    std::string Lower(std::string Text) {
        std::ranges::transform(Text, Text.begin(), [](unsigned char C) { return static_cast<char>(std::tolower(C)); });
        return Text;
    }

    void ReplaceAll(std::string& Text, const std::string& From, const std::string& To) {
        if (From.empty()) {
            return;
        }
        for (std::size_t Pos = Text.find(From); Pos != std::string::npos; Pos = Text.find(From, Pos + To.size())) {
            Text.replace(Pos, From.size(), To);
        }
    }
} // namespace

const std::set<std::string>& FixtureScrubber::IdentityKeys() {
    static const std::set<std::string> Keys = {
        "accountname", "channelhandle", "email", "visitordata", "datasyncid", "delegatedsessionid",
        "accountbyline", "obfuscatedgaiaid", "sessionid", "serializedclientinfo",
    };
    return Keys;
}

void FixtureScrubber::AddIdentityString(std::string Value) {
    if (Value.size() >= 3) { // too-short values would shred unrelated text
        IdentityStrings.insert(std::move(Value));
    }
}

void FixtureScrubber::CollectAndReplaceKeys(nlohmann::json& Node) {
    if (Node.is_object()) {
        for (auto& [Key, Value] : Node.items()) {
            if (IdentityKeys().contains(Lower(Key))) {
                // Remember the identity text (string, or runs[].text/simpleText) before replacing.
                std::vector<nlohmann::json*> Strings;
                std::function<void(nlohmann::json&)> Gather = [&](nlohmann::json& N) {
                    if (N.is_string()) { Strings.push_back(&N); }
                    else if (N.is_structured()) { for (auto& Child : N) { Gather(Child); } }
                };
                Gather(Value);
                for (nlohmann::json* S : Strings) {
                    AddIdentityString(S->get<std::string>());
                    *S = "REDACTED_" + Lower(Key);
                }
                continue;
            }
            // The user's own channel id shows up as a browseId under the account header.
            if (Lower(Key) == "accountphoto" && Value.is_object()) {
                Value = {{"thumbnails", nlohmann::json::array({{{"url", "https://example.invalid/avatar.jpg"}, {"width", 88}, {"height", 88}}})}};
                continue;
            }
            CollectAndReplaceKeys(Value);
        }
    } else if (Node.is_array()) {
        for (auto& Child : Node) {
            CollectAndReplaceKeys(Child);
        }
    }
}

void FixtureScrubber::RewriteStrings(nlohmann::json& Node) const {
    if (Node.is_string()) {
        std::string Text = Node.get<std::string>();
        for (const std::string& Identity : IdentityStrings) {
            ReplaceAll(Text, Identity, "REDACTED_IDENTITY");
        }
        Node = Logger::Redact(Text);
    } else if (Node.is_structured()) {
        for (auto& Child : Node) {
            RewriteStrings(Child);
        }
    }
}

void FixtureScrubber::Scrub(nlohmann::json& Document) {
    CollectAndReplaceKeys(Document);
    RewriteStrings(Document);
}

} // namespace unsignedhx
