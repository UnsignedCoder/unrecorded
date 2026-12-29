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

    char FoldAscii(const char C) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(C)));
    }

    // Case-insensitive (ASCII) so "JANE Q LISTENER" and "jane q listener's mix" go too: a name in
    // a title or byline is not always in the case the account header has it.
    void ReplaceAll(std::string& Text, const std::string& From, const std::string& To) {
        if (From.empty() || Text.size() < From.size()) {
            return;
        }
        std::string Out;
        std::size_t Pos = 0;
        while (Pos < Text.size()) {
            const bool bMatch = Text.size() - Pos >= From.size() &&
                                std::equal(From.begin(), From.end(), Text.begin() + static_cast<std::ptrdiff_t>(Pos),
                                           [](const char A, const char B) { return FoldAscii(A) == FoldAscii(B); });
            if (bMatch) {
                Out += To;
                Pos += From.size();
            } else {
                Out += Text[Pos];
                ++Pos;
            }
        }
        Text = std::move(Out);
    }

    // Objects that describe the signed-in account itself (account menu header, account switcher
    // rows). Inside them a channel id or browse id is the user's own channel, not catalogue data.
    bool IsAccountObject(const std::string& LowerKey) {
        return LowerKey == "activeaccountheaderrenderer" || LowerKey == "accountitem" || LowerKey == "accountitemrenderer";
    }

    bool IsChannelIdKey(const std::string& LowerKey) {
        return LowerKey == "channelid" || LowerKey == "browseid";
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

void FixtureScrubber::CollectAndReplaceKeys(nlohmann::json& Node, const bool bInAccount) {
    if (Node.is_object()) {
        for (auto& [Key, Value] : Node.items()) {
            const std::string LowerKey = Lower(Key);
            if (IdentityKeys().contains(LowerKey) || (bInAccount && IsChannelIdKey(LowerKey) && Value.is_string())) {
                // Remember the identity text (string, or runs[].text/simpleText) before replacing.
                std::vector<nlohmann::json*> Strings;
                std::function<void(nlohmann::json&)> Gather = [&](nlohmann::json& N) {
                    if (N.is_string()) { Strings.push_back(&N); }
                    else if (N.is_structured()) { for (auto& Child : N) { Gather(Child); } }
                };
                Gather(Value);
                for (nlohmann::json* S : Strings) {
                    AddIdentityString(S->get<std::string>());
                    *S = "REDACTED_" + LowerKey;
                }
                continue;
            }
            // The account photo is the user's face: replaced by a neutral placeholder.
            if (LowerKey == "accountphoto" && Value.is_object()) {
                Value = {{"thumbnails", nlohmann::json::array({{{"url", "https://example.invalid/avatar.jpg"}, {"width", 88}, {"height", 88}}})}};
                continue;
            }
            CollectAndReplaceKeys(Value, bInAccount || IsAccountObject(LowerKey));
        }
    } else if (Node.is_array()) {
        for (auto& Child : Node) {
            CollectAndReplaceKeys(Child, bInAccount);
        }
    }
}

void FixtureScrubber::RewriteStrings(nlohmann::json& Node) const {
    if (Node.is_string()) {
        std::string Text = Node.get<std::string>();
        // Longest first: with "Jane" and "Jane Q Listener" both known, replacing "Jane" first
        // would leave " Q Listener" behind.
        std::vector<const std::string*> ByLength;
        ByLength.reserve(IdentityStrings.size());
        for (const std::string& Identity : IdentityStrings) {
            ByLength.push_back(&Identity);
        }
        std::ranges::stable_sort(ByLength, [](const std::string* A, const std::string* B) { return A->size() > B->size(); });
        for (const std::string* Identity : ByLength) {
            ReplaceAll(Text, *Identity, "REDACTED_IDENTITY");
        }
        Node = Logger::Redact(Text);
    } else if (Node.is_structured()) {
        for (auto& Child : Node) {
            RewriteStrings(Child);
        }
    }
}

void FixtureScrubber::Scrub(nlohmann::json& Document) {
    CollectAndReplaceKeys(Document, false);
    RewriteStrings(Document);
}

} // namespace unsignedhx
