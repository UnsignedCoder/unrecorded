#include "engine/Public/InnerTube/AccountManager.h"

#include <nlohmann/json.hpp>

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
