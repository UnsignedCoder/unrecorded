#include "engine/Public/Assistant/SafeMarkdown.h"

#include <algorithm>
#include <format>

#include "engine/Public/Assistant/UntrustedText.h"

namespace unsignedhx {

namespace {
    void Escape(const std::string_view Text, std::string& Out) {
        for (const char C : Text) {
            switch (C) {
                case '&': Out += "&amp;"; break;
                case '<': Out += "&lt;"; break;
                case '>': Out += "&gt;"; break;
                case '"': Out += "&quot;"; break;
                default:  Out += C; break;
            }
        }
    }

    /** Inline formatting state with a tag stack, so emitted tags always nest correctly. */
    struct InlineWriter {
        SafeRendering& Out;
        const std::vector<std::string>& Hosts;
        std::vector<char> Open; // 'b', 'i'

        void Text(const std::string_view T) {
            Escape(T, Out.StyledText);
            Out.PlainText.append(T);
        }
        void Toggle(const char Tag) {
            const auto It = std::ranges::find(Open, Tag);
            if (It == Open.end()) {
                Open.push_back(Tag);
                Out.StyledText += std::format("<{}>", Tag);
                return;
            }
            // Close down to Tag, then reopen the ones above it.
            std::vector<char> Reopen(It + 1, Open.end());
            for (auto R = Open.rbegin(); R != Open.rend(); ++R) {
                Out.StyledText += std::format("</{}>", *R);
                if (*R == Tag) {
                    break;
                }
            }
            Open.erase(It, Open.end());
            for (const char T : Reopen) {
                Open.push_back(T);
                Out.StyledText += std::format("<{}>", T);
            }
        }
        void CloseAll() {
            for (auto R = Open.rbegin(); R != Open.rend(); ++R) {
                Out.StyledText += std::format("</{}>", *R);
            }
            Open.clear();
        }
        void Link(const std::string_view Label, const std::string_view Url) {
            if (SafeMarkdown::IsClickable(Url, Hosts)) {
                Out.StyledText += std::format("<a href=\"link:{}\">", Out.Links.size());
                Escape(Label, Out.StyledText);
                Out.StyledText += "</a>";
                Out.PlainText.append(Label);
                Out.Links.emplace_back(Url);
                return;
            }
            // Not allowlisted: visible, never clickable, so the user sees exactly where it points.
            if (Label == Url) {
                Text(Url);
            } else {
                Text(Label);
                Text(" (");
                Text(Url);
                Text(")");
            }
        }
    };

    bool StartsUrl(const std::string_view Line, const std::size_t I) {
        const std::string_view Rest = Line.substr(I);
        return (Rest.starts_with("https://") || Rest.starts_with("http://")) && (I == 0 || Line[I - 1] == ' ' || Line[I - 1] == '(');
    }

    void RenderInline(const std::string_view Line, InlineWriter& W) {
        std::size_t I = 0;
        bool bCode = false;
        std::size_t Plain = 0; // start of a pending run of ordinary text
        const auto Flush = [&](const std::size_t Upto) {
            if (Upto > Plain) {
                W.Text(Line.substr(Plain, Upto - Plain));
            }
        };
        while (I < Line.size()) {
            const char C = Line[I];
            if (C == '`') {
                Flush(I);
                W.Out.StyledText += bCode ? "</tt>" : "<tt>";
                bCode = !bCode;
                Plain = ++I;
                continue;
            }
            if (bCode) {
                ++I;
                continue;
            }
            if (C == '!' && I + 1 < Line.size() && Line[I + 1] == '[') {
                const std::size_t Close = Line.find("](", I + 2);
                const std::size_t End = Close == std::string_view::npos ? std::string_view::npos : Line.find(')', Close + 2);
                if (End != std::string_view::npos) {
                    Flush(I);
                    W.Text("[image: ");
                    W.Text(Line.substr(I + 2, Close - I - 2));
                    W.Text("]");
                    Plain = I = End + 1;
                    continue;
                }
            }
            if (C == '[') {
                const std::size_t Close = Line.find("](", I + 1);
                const std::size_t End = Close == std::string_view::npos ? std::string_view::npos : Line.find(')', Close + 2);
                if (End != std::string_view::npos && Line.substr(I + 1, Close - I - 1).find('[') == std::string_view::npos) {
                    Flush(I);
                    W.Link(Line.substr(I + 1, Close - I - 1), Line.substr(Close + 2, End - Close - 2));
                    Plain = I = End + 1;
                    continue;
                }
            }
            if ((C == 'h') && StartsUrl(Line, I)) {
                std::size_t End = I;
                while (End < Line.size() && Line[End] != ' ' && Line[End] != ')' && Line[End] != '<' && Line[End] != '>') {
                    ++End;
                }
                while (End > I && std::string_view(".,;:!?'\"").find(Line[End - 1]) != std::string_view::npos) {
                    --End;
                }
                Flush(I);
                const std::string_view Url = Line.substr(I, End - I);
                W.Link(Url, Url);
                Plain = I = End;
                continue;
            }
            if (C == '*' && I + 1 < Line.size() && Line[I + 1] == '*') {
                Flush(I);
                W.Toggle('b');
                Plain = I += 2;
                continue;
            }
            if (C == '*' || C == '_') {
                const bool bOpening = std::ranges::find(W.Open, 'i') == W.Open.end();
                const bool bWordStart = I == 0 || Line[I - 1] == ' ';
                const bool bHasNext = I + 1 < Line.size();
                const bool bWordEnd = !bHasNext || Line[I + 1] == ' ' || std::string_view(".,;:!?").find(Line[I + 1]) != std::string_view::npos;
                if ((bOpening && bWordStart && bHasNext && Line[I + 1] != ' ') || (!bOpening && !bWordStart && bWordEnd)) {
                    Flush(I);
                    W.Toggle('i');
                    Plain = ++I;
                    continue;
                }
            }
            ++I;
        }
        Flush(Line.size());
        if (bCode) {
            W.Out.StyledText += "</tt>";
        }
        W.CloseAll();
    }
} // namespace

std::vector<std::string> SafeMarkdown::DefaultLinkHosts() {
    return {"music.youtube.com", "www.youtube.com", "youtube.com"};
}

bool SafeMarkdown::IsClickable(const std::string_view Url, const std::vector<std::string>& LinkHosts) {
    if (!Url.starts_with("https://") || Url.size() > 2048) {
        return false;
    }
    if (std::ranges::any_of(Url, [](const char C) { return static_cast<unsigned char>(C) >= 0x80 || static_cast<unsigned char>(C) <= 0x20 || C == '\\' || C == '"'; })) {
        return false;
    }
    const std::string_view Rest = Url.substr(8);
    const std::string_view Host = Rest.substr(0, Rest.find_first_of("/?#"));
    if (Host.find_first_of("@:") != std::string_view::npos) {
        return false; // user info or port: the visible host may not be the real one
    }
    std::string Lower(Host);
    std::ranges::transform(Lower, Lower.begin(), [](const unsigned char C) { return static_cast<char>(std::tolower(C)); });
    if (std::ranges::find(LinkHosts, Lower) == LinkHosts.end()) {
        return false;
    }
    // Allowlisted hosts still have open redirects (youtube.com/redirect?q=..., attribution_link):
    // the classic allowlist bypass (ChatGPT url_safe, Bard). Refuse those paths and any URL that
    // carries another URL.
    std::string Rest2(Rest.substr(Host.size()));
    std::ranges::transform(Rest2, Rest2.begin(), [](const unsigned char C) { return static_cast<char>(std::tolower(C)); });
    for (const std::string_view Bad : {"/redirect", "/attribution_link", "/url", "/signin", "/logout"}) {
        if (Rest2.starts_with(Bad)) {
            return false;
        }
    }
    return Rest2.find("http") == std::string::npos && Rest2.find("%2f%2f") == std::string::npos && Rest2.find("//") == std::string::npos;
}

SafeRendering SafeMarkdown::Render(const std::string_view Text, const std::vector<std::string>& LinkHosts, const std::size_t MaxBytes) {
    SafeRendering Out;
    const std::string Clean = UntrustedText::Clean(Text, MaxBytes, true, &Out.RemovedInvisible);
    InlineWriter W{Out, LinkHosts, {}};
    bool bFence = false;
    bool bFirstLine = true;
    std::size_t Start = 0;
    while (Start <= Clean.size()) {
        const std::size_t End = std::min(Clean.find('\n', Start), Clean.size());
        std::string_view Line = std::string_view(Clean).substr(Start, End - Start);
        Start = End + 1;
        if (!bFirstLine) {
            Out.StyledText += "<br>";
            Out.PlainText += '\n';
        }
        bFirstLine = false;
        if (Line.starts_with("```")) {
            bFence = !bFence;
            continue;
        }
        if (bFence) {
            Out.StyledText += "<tt>";
            Escape(Line, Out.StyledText);
            Out.StyledText += "</tt>";
            Out.PlainText.append(Line);
            continue;
        }
        std::size_t Hashes = 0;
        while (Hashes < Line.size() && Hashes < 6 && Line[Hashes] == '#') {
            ++Hashes;
        }
        if (Hashes > 0 && Hashes < Line.size() && Line[Hashes] == ' ') {
            Out.StyledText += "<b>";
            W.Open.push_back('b');
            RenderInline(Line.substr(Hashes + 1), W);
            continue;
        }
        if (Line.starts_with("- ") || Line.starts_with("* ")) {
            Out.StyledText += "&#8226; ";
            Out.PlainText += "\xE2\x80\xA2 ";
            Line.remove_prefix(2);
        }
        RenderInline(Line, W);
        if (End == Clean.size()) {
            break;
        }
    }
    return Out;
}

std::string SafeMarkdown::ToPlainText(const std::string_view Text, const std::size_t MaxBytes) {
    SafeRendering R = Render(Text, {}, MaxBytes);
    return R.PlainText;
}

} // namespace unsignedhx
