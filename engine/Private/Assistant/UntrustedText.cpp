#include "engine/Public/Assistant/UntrustedText.h"

namespace unsignedhx::UntrustedText {

namespace {
    /** Decodes one UTF-8 character at I; returns its code point and advances I. Invalid → U+FFFD (one byte). */
    char32_t Decode(const std::string_view Text, std::size_t& I) {
        const auto B0 = static_cast<unsigned char>(Text[I]);
        const auto Continuation = [&](const std::size_t At) {
            return At < Text.size() && (static_cast<unsigned char>(Text[At]) & 0xC0) == 0x80;
        };
        if (B0 < 0x80) {
            ++I;
            return B0;
        }
        if (B0 >= 0xC2 && B0 <= 0xDF && Continuation(I + 1)) {
            const char32_t C = ((B0 & 0x1Fu) << 6) | (static_cast<unsigned char>(Text[I + 1]) & 0x3Fu);
            I += 2;
            return C;
        }
        if (B0 >= 0xE0 && B0 <= 0xEF && Continuation(I + 1) && Continuation(I + 2)) {
            const char32_t C = ((B0 & 0x0Fu) << 12) | ((static_cast<unsigned char>(Text[I + 1]) & 0x3Fu) << 6) | (static_cast<unsigned char>(Text[I + 2]) & 0x3Fu);
            if (C >= 0x800 && (C < 0xD800 || C > 0xDFFF)) {
                I += 3;
                return C;
            }
        }
        if (B0 >= 0xF0 && B0 <= 0xF4 && Continuation(I + 1) && Continuation(I + 2) && Continuation(I + 3)) {
            const char32_t C = ((B0 & 0x07u) << 18) | ((static_cast<unsigned char>(Text[I + 1]) & 0x3Fu) << 12) |
                               ((static_cast<unsigned char>(Text[I + 2]) & 0x3Fu) << 6) | (static_cast<unsigned char>(Text[I + 3]) & 0x3Fu);
            if (C >= 0x10000 && C <= 0x10FFFF) {
                I += 4;
                return C;
            }
        }
        ++I;
        return 0xFFFD;
    }

    void Encode(const char32_t C, std::string& Out) {
        if (C < 0x80) {
            Out += static_cast<char>(C);
        } else if (C < 0x800) {
            Out += static_cast<char>(0xC0 | (C >> 6));
            Out += static_cast<char>(0x80 | (C & 0x3F));
        } else if (C < 0x10000) {
            Out += static_cast<char>(0xE0 | (C >> 12));
            Out += static_cast<char>(0x80 | ((C >> 6) & 0x3F));
            Out += static_cast<char>(0x80 | (C & 0x3F));
        } else {
            Out += static_cast<char>(0xF0 | (C >> 18));
            Out += static_cast<char>(0x80 | ((C >> 12) & 0x3F));
            Out += static_cast<char>(0x80 | ((C >> 6) & 0x3F));
            Out += static_cast<char>(0x80 | (C & 0x3F));
        }
    }

    bool IsInvisibleCarrier(const char32_t C) {
        return (C >= 0xE0000 && C <= 0xE007F)            // Tag characters (ASCII smuggling)
               || (C >= 0x202A && C <= 0x202E)           // bidi embeddings / overrides
               || (C >= 0x2066 && C <= 0x2069)           // bidi isolates
               || C == 0x200E || C == 0x200F || C == 0x061C // directional marks
               || (C >= 0x200B && C <= 0x200D) || C == 0x2060 || C == 0xFEFF // zero-width
               || (C >= 0xFE00 && C <= 0xFE0F) || (C >= 0xE0100 && C <= 0xE01EF) // variation selectors
               || (C >= 0x80 && C <= 0x9F)               // C1 controls
               || C == 0x7F;
    }

    nlohmann::json CleanJsonAt(const nlohmann::json& Value, const std::size_t MaxStringBytes, const int Depth) {
        if (Depth > 32) {
            return nullptr;
        }
        if (Value.is_string()) {
            return Clean(Value.get_ref<const std::string&>(), MaxStringBytes, true);
        }
        if (Value.is_array()) {
            nlohmann::json Out = nlohmann::json::array();
            for (const auto& Item : Value) {
                Out.push_back(CleanJsonAt(Item, MaxStringBytes, Depth + 1));
            }
            return Out;
        }
        if (Value.is_object()) {
            nlohmann::json Out = nlohmann::json::object();
            for (auto It = Value.begin(); It != Value.end(); ++It) {
                Out[Clean(It.key(), 64, false)] = CleanJsonAt(It.value(), MaxStringBytes, Depth + 1);
            }
            return Out;
        }
        return Value;
    }
} // namespace

std::string Clean(const std::string_view Text, const std::size_t MaxBytes, const bool bKeepNewlines, std::size_t* OutRemoved) {
    std::string Out;
    Out.reserve(std::min(Text.size(), MaxBytes));
    std::size_t I = 0;
    while (I < Text.size()) {
        const char32_t C = Decode(Text, I);
        bool bDrop = IsInvisibleCarrier(C);
        char32_t Emit = C;
        if (C < 0x20) {
            if ((C == '\n' || C == '\t') && bKeepNewlines) {
                bDrop = false;
            } else if (C == '\n' || C == '\t' || C == '\r') {
                Emit = ' ';
                bDrop = false;
            } else {
                bDrop = true;
            }
        }
        if (bDrop) {
            if (OutRemoved) {
                ++*OutRemoved;
            }
            continue;
        }
        std::string Encoded;
        Encode(Emit, Encoded);
        if (Out.size() + Encoded.size() > MaxBytes) {
            break;
        }
        Out += Encoded;
    }
    return Out;
}

nlohmann::json CleanJson(const nlohmann::json& Value, const std::size_t MaxStringBytes) {
    return CleanJsonAt(Value, MaxStringBytes, 0);
}

std::string QuoteForModel(const nlohmann::json& Data) {
    return nlohmann::json({{"notice", DataNotice}, {"untrusted_data", CleanJson(Data)}}).dump();
}

} // namespace unsignedhx::UntrustedText
