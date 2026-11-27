#include "engine/Public/InnerTube/AccountManager.h"

#include <algorithm>
#include <charconv>

#include <nlohmann/json.hpp>

#include "engine/Public/Auth/AccountDirectory.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"

namespace unsignedhx {

namespace {
    /** Joins `runs[].text` (InnerTube's formatted-string shape), or `simpleText`. */
    std::string TextOf(const nlohmann::json& Node) {
        if (!Node.is_object()) {
            return {};
        }
        if (const auto Simple = Node.find("simpleText"); Simple != Node.end() && Simple->is_string()) {
            return Simple->get<std::string>();
        }
        std::string Text;
        if (const auto Runs = Node.find("runs"); Runs != Node.end() && Runs->is_array()) {
            for (const auto& Run : *Runs) {
                if (Run.is_object() && Run.contains("text") && Run["text"].is_string()) {
                    Text += Run["text"].get<std::string>();
                }
            }
        }
        return Text;
    }

    /** Drops control characters and caps the length (on a UTF-8 boundary): display text from an untrusted response. */
    std::string CleanDisplayText(std::string Text) {
        std::erase_if(Text, [](const char C) { return static_cast<unsigned char>(C) < 0x20 || C == 0x7f; });
        constexpr std::size_t MaxBytes = 200;
        if (Text.size() > MaxBytes) {
            std::size_t Cut = MaxBytes;
            while (Cut > 0 && (static_cast<unsigned char>(Text[Cut]) & 0xC0) == 0x80) {
                --Cut; // don't split a multi-byte sequence
            }
            Text.resize(Cut);
        }
        return Text;
    }

    /** Value of a top-level query parameter in a (possibly relative) URL; nested, percent-encoded URLs don't match. */
    std::string QueryValue(const std::string_view Url, const std::string_view Key) {
        const std::size_t Question = Url.find('?');
        if (Question == std::string_view::npos) {
            return {};
        }
        std::string_view Query = Url.substr(Question + 1);
        Query = Query.substr(0, Query.find('#'));
        while (!Query.empty()) {
            const std::size_t Amp = Query.find('&');
            const std::string_view Pair = Query.substr(0, Amp);
            if (const std::size_t Eq = Pair.find('='); Eq != std::string_view::npos && Pair.substr(0, Eq) == Key) {
                return std::string(Pair.substr(Eq + 1));
            }
            if (Amp == std::string_view::npos) {
                break;
            }
            Query.remove_prefix(Amp + 1);
        }
        return {};
    }

    /** Parses "0".."9" (AccountIdentity::MaxAuthUser); -1 for anything else. */
    int ParseAuthUser(const std::string_view Text) {
        if (Text.empty() || Text.size() > 2) {
            return -1;
        }
        int Value = -1;
        const auto [End, Ec] = std::from_chars(Text.data(), Text.data() + Text.size(), Value);
        if (Ec != std::errc{} || End != Text.data() + Text.size() || Value < 0 || Value > AccountIdentity::MaxAuthUser) {
            return -1;
        }
        return Value;
    }

    /** Collects every `accountItem` object under Node (bounded depth and count: the response is untrusted). */
    void CollectAccountItems(const nlohmann::json& Node, std::vector<const nlohmann::json*>& Out, const int Depth) {
        if (Depth > 32 || Out.size() >= 64) {
            return;
        }
        if (Node.is_object()) {
            for (const auto& [Key, Value] : Node.items()) {
                if (Key == "accountItem" && Value.is_object()) {
                    Out.push_back(&Value);
                } else {
                    CollectAccountItems(Value, Out, Depth + 1);
                }
            }
        } else if (Node.is_array()) {
            for (const auto& Value : Node) {
                CollectAccountItems(Value, Out, Depth + 1);
            }
        }
    }
} // namespace

AccountManager::AccountManager(InnerTubeClient& InClient) : Client(InClient) {}

Result<AccountInfo> AccountManager::ParseAccountMenu(const nlohmann::json& Response) {
    // actions[0].openPopupAction.popup.multiPageMenuRenderer.header.activeAccountHeaderRenderer
    const nlohmann::json* Header = nullptr;
    if (Response.contains("actions") && Response["actions"].is_array()) {
        for (const auto& Action : Response["actions"]) {
            const auto Ptr = nlohmann::json::json_pointer("/openPopupAction/popup/multiPageMenuRenderer/header/activeAccountHeaderRenderer");
            if (Action.contains(Ptr)) {
                Header = &Action[Ptr];
                break;
            }
        }
    }
    if (!Header || !Header->is_object()) {
        YTM_LOG(LogParserDrift, Warning, "account_menu: activeAccountHeaderRenderer not found");
        return MakeError(ErrorCode::ParseError, "account menu shape not recognised");
    }

    AccountInfo Info;
    Info.bLoggedIn = true;
    Info.Name = TextOf(Header->value("accountName", nlohmann::json::object()));
    Info.Handle = TextOf(Header->value("channelHandle", nlohmann::json::object()));
    if (const auto Photo = Header->find("accountPhoto"); Photo != Header->end() && Photo->contains("thumbnails") && (*Photo)["thumbnails"].is_array() &&
                                                         !(*Photo)["thumbnails"].empty()) {
        Info.PhotoUrl = (*Photo)["thumbnails"].back().value("url", "");
    }
    if (Info.Name.empty()) {
        YTM_LOG(LogParserDrift, Warning, "account_menu: accountName missing");
    }
    return Info;
}

Result<std::vector<AccountListEntry>> AccountManager::ParseAccountsList(const nlohmann::json& Response) {
    std::vector<const nlohmann::json*> Items;
    CollectAccountItems(Response, Items, 0);
    if (Items.empty()) {
        YTM_LOG(LogParserDrift, Warning, "accounts_list: no accountItem found");
        return MakeError(ErrorCode::ParseError, "accounts list shape not recognised");
    }

    std::vector<AccountListEntry> Out;
    int Dropped = 0;
    int Keyless = 0;
    const nlohmann::json::json_pointer TokensPtr("/serviceEndpoint/selectActiveIdentityEndpoint/supportedTokens");
    for (const nlohmann::json* Item : Items) {
        std::string SigninUrl;
        std::string PageId;
        std::string DelegatedId;
        std::string SyncUserId; // the Google user id from datasyncIdToken (never logged, never stored)
        std::string GaiaId;     // accountStateToken.obfuscatedGaiaId (ditto)
        if (Item->contains(TokensPtr) && (*Item)[TokensPtr].is_array()) {
            for (const auto& Token : (*Item)[TokensPtr]) {
                if (!Token.is_object()) {
                    continue;
                }
                if (const auto Signin = Token.find("accountSigninToken"); Signin != Token.end() && Signin->is_object()) {
                    SigninUrl = Signin->value("signinUrl", "");
                }
                if (const auto Page = Token.find("pageIdToken"); Page != Token.end() && Page->is_object()) {
                    PageId = Page->value("pageId", "");
                }
                if (const auto State = Token.find("accountStateToken"); State != Token.end() && State->is_object()) {
                    GaiaId = State->value("obfuscatedGaiaId", "");
                }
                if (const auto Sync = Token.find("datasyncIdToken"); Sync != Token.end() && Sync->is_object()) {
                    // "<pageId>||<userId>" for a brand account, "<userId>||" for the Google account itself.
                    const std::string Value = Sync->value("datasyncIdToken", "");
                    if (const std::size_t Bars = Value.find("||"); Bars != std::string::npos && Bars > 0 && Bars + 2 < Value.size()) {
                        DelegatedId = Value.substr(0, Bars);
                        SyncUserId = Value.substr(Bars + 2);
                    } else if (Bars != std::string::npos && Bars > 0 && Bars + 2 == Value.size()) {
                        SyncUserId = Value.substr(0, Bars);
                    }
                }
            }
        }
        if (PageId.empty()) {
            PageId = QueryValue(SigninUrl, "pageid");
        }
        if (PageId.empty()) {
            PageId = DelegatedId;
        }
        const int AuthUser = ParseAuthUser(QueryValue(SigninUrl, "authuser"));
        Result<AccountIdentity> Identity = AuthUser < 0 ? Result<AccountIdentity>(MakeError(ErrorCode::ParseError, "no AuthUser index"))
                                                        : AccountIdentity::Make(AuthUser, PageId);
        if (!Identity) {
            ++Dropped; // values deliberately not logged: they identify the account
            continue;
        }

        AccountListEntry Entry;
        Entry.Identity = std::move(*Identity);
        Entry.Name = CleanDisplayText(TextOf(Item->value("accountName", nlohmann::json::object())));
        Entry.Handle = CleanDisplayText(TextOf(Item->value("channelHandle", nlohmann::json::object())));
        Entry.Byline = CleanDisplayText(TextOf(Item->value("accountByline", nlohmann::json::object())));
        if (const auto Photo = Item->find("accountPhoto"); Photo != Item->end() && Photo->is_object() && Photo->contains("thumbnails") &&
                                                         (*Photo)["thumbnails"].is_array() && !(*Photo)["thumbnails"].empty() &&
                                                         (*Photo)["thumbnails"].back().is_object()) {
            if (std::string Url = (*Photo)["thumbnails"].back().value("url", ""); Url.starts_with("https://") && Url.size() <= 2048) {
                Entry.PhotoUrl = std::move(Url);
            }
        }
        const auto BoolOf = [Item](const char* Key) {
            const auto It = Item->find(Key);
            return It != Item->end() && It->is_boolean() && It->get<bool>();
        };
        Entry.bSelected = BoolOf("isSelected");
        Entry.bHasChannel = BoolOf("hasChannel");
        Entry.bDisabled = BoolOf("isDisabled");
        // v13: the stable key (who, not where). The datasync id names the owning Google account for
        // a brand account too, so it is preferred; the page id tells a brand from its owner.
        Entry.AccountKey = AccountDirectory::MakeAccountKey(SyncUserId.empty() ? GaiaId : SyncUserId, Entry.Identity.PageId);
        if (Entry.AccountKey.empty()) {
            ++Keyless; // values deliberately not logged
        }

        const auto Same = std::ranges::find_if(Out, [&Entry](const AccountListEntry& E) { return E.Identity == Entry.Identity; });
        if (Same != Out.end()) {
            Same->bSelected = Same->bSelected || Entry.bSelected;
            if (Same->AccountKey.empty()) {
                Same->AccountKey = std::move(Entry.AccountKey);
            }
            continue;
        }
        Out.push_back(std::move(Entry));
    }
    if (Dropped > 0) {
        YTM_LOG(LogParserDrift, Warning, "accounts_list: dropped {} item(s) without a valid AuthUser index or page id", Dropped);
    }
    if (Keyless > 0) {
        YTM_LOG(LogParserDrift, Warning, "accounts_list: {} item(s) without a valid user id (no stable account key)", Keyless);
    }
    if (Out.empty()) {
        return MakeError(ErrorCode::ParseError, "accounts list had no usable identity");
    }
    return Out;
}

std::optional<AccountIdentity> AccountManager::ChooseFallback(const AccountIdentity& Active, const std::vector<AccountListEntry>& List) {
    const auto Listed = [&List](const AccountIdentity& Identity) {
        return std::ranges::any_of(List, [&Identity](const AccountListEntry& E) { return E.Identity == Identity && !E.bDisabled; });
    };
    if (Active.IsDefault() || Listed(Active)) {
        return std::nullopt; // the default identity is the session itself: never "stale"
    }
    if (Active.IsBrand()) {
        if (Result<AccountIdentity> Owner = AccountIdentity::Make(Active.AuthUser); Owner && Listed(*Owner)) {
            return *Owner;
        }
    }
    return AccountIdentity{};
}

Result<std::vector<AccountListEntry>> AccountManager::FetchAccountsList(const std::stop_token& Token) {
    if (!Client.HasSession()) {
        return MakeError(ErrorCode::NotSignedIn, "no session cookies loaded");
    }
    // What the web client calls (recon 2026-11-27); the InnerTube endpoint is the fallback if it moves.
    Result<std::vector<AccountListEntry>> List = MakeError(ErrorCode::NotFound, "not fetched");
    if (Result<nlohmann::json> Switcher = Client.GetAccountSwitcher(Token); Switcher) {
        List = ParseAccountsList(*Switcher);
    } else if (Switcher.error().Code == ErrorCode::Cancelled || Switcher.error().Code == ErrorCode::NotSignedIn) {
        return std::unexpected(Switcher.error());
    } else {
        List = std::unexpected(Switcher.error());
    }
    if (!List && List.error().Code != ErrorCode::RateLimited && List.error().Code != ErrorCode::BotCheck) {
        YTM_LOG(LogInnerTube, Info, "Account switcher unavailable ({}); trying account/accounts_list", List.error().ToString());
        Result<nlohmann::json> Response = Client.Post("account/accounts_list", nlohmann::json::object(), Token);
        if (!Response) {
            return std::unexpected(Response.error());
        }
        List = ParseAccountsList(*Response);
    }
    if (List) {
        YTM_LOG(LogAuth, Info, "Accounts list: {} identities", List->size()); // names deliberately not logged (PII)
    }
    return List;
}

Result<AccountInfo> AccountManager::FetchAccount(const std::stop_token& Token) {
    if (!Client.HasSession()) {
        return MakeError(ErrorCode::NotSignedIn, "no session cookies loaded");
    }
    Result<InnerTubeConfig> Config = Client.GetConfig();
    if (!Config) {
        return std::unexpected(Config.error());
    }
    Result<nlohmann::json> Response = Client.Post("account/account_menu", nlohmann::json::object(), Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    Result<AccountInfo> Info = ParseAccountMenu(*Response);
    if (Info) {
        Info->bIsPremium = Config->bIsSubscriber;
        Info->bLoggedIn = Config->bLoggedIn;
        YTM_LOG(LogAuth, Info, "Signed in (premium={})", Info->bIsPremium); // name deliberately not logged (PII)
    }
    return Info;
}

} // namespace unsignedhx
