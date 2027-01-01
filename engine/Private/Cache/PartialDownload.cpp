#include "engine/Public/Cache/PartialDownload.h"

#include <algorithm>
#include <cstring>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    constexpr std::string_view AadLabel = "ytm-desktop.partial.v1";
    constexpr std::uint8_t FormatVersion = 1;
    constexpr std::size_t HeaderBytes = 28;
    constexpr std::uint32_t MetaIndex = 0xFFFFFFFFu;
    /** The meta record is a small JSON object. */
    constexpr std::uint32_t MaxMetaBytes = 4096;
    constexpr std::size_t RecordOverhead = AesGcm::NonceBytes + AesGcm::TagBytes;

    std::vector<std::uint8_t> MetaOf(const DownloadSourceId& Source) {
        const std::string Text = nlohmann::json({{"itag", Source.Itag}, {"total", Source.TotalBytes}, {"version", Source.Version}}).dump();
        return {Text.begin(), Text.end()};
    }

    bool MetaMatches(const std::vector<std::uint8_t>& Plain, const DownloadSourceId& Source) {
        const Result<nlohmann::json> Json = ParseJson(std::string_view(reinterpret_cast<const char*>(Plain.data()), Plain.size()));
        if (!Json || !Json->is_object()) {
            return false;
        }
        const auto Itag = Json->find("itag");
        const auto Total = Json->find("total");
        const auto Version = Json->find("version");
        return Itag != Json->end() && Itag->is_number_integer() && Itag->get<std::int64_t>() == Source.Itag && Total != Json->end() &&
               Total->is_number_unsigned() && Total->get<std::uint64_t>() == Source.TotalBytes && Version != Json->end() && Version->is_string() &&
               Version->get_ref<const std::string&>() == Source.Version;
    }
} // namespace

std::vector<std::uint8_t> PartialDownload::AadFor(const std::uint32_t Index) const {
    std::vector<std::uint8_t> Aad(AadLabel.begin(), AadLabel.end());
    Aad.insert(Aad.end(), Salt.begin(), Salt.end());
    Aad.insert(Aad.end(), {static_cast<std::uint8_t>(Index >> 24), static_cast<std::uint8_t>(Index >> 16), static_cast<std::uint8_t>(Index >> 8),
                           static_cast<std::uint8_t>(Index), static_cast<std::uint8_t>(VideoId.size() >> 8), static_cast<std::uint8_t>(VideoId.size())});
    Aad.insert(Aad.end(), VideoId.begin(), VideoId.end());
    return Aad;
}

Result<std::vector<std::uint8_t>> PartialDownload::Seal(const std::uint32_t Index, const std::span<const std::uint8_t> Plain) const {
    Result<std::vector<std::uint8_t>> Record = AesGcm::RandomBytes(AesGcm::NonceBytes);
    if (!Record) {
        return Record;
    }
    const Result<std::vector<std::uint8_t>> Sealed = Cipher->Seal(*Record, AadFor(Index), Plain);
    if (!Sealed) {
        return std::unexpected(Sealed.error());
    }
    Record->insert(Record->end(), Sealed->begin(), Sealed->end());
    return Record;
}

Result<std::unique_ptr<PartialDownload>> PartialDownload::Open(const std::filesystem::path& Path, std::shared_ptr<const AesGcm> Cipher,
                                                               const std::string_view VideoId, const DownloadSourceId& Source,
                                                               std::vector<std::uint8_t>& OutBytes) {
    if (VideoId.empty() || VideoId.size() > 1024 || Source.TotalBytes == 0 || Source.TotalBytes / RecordBytes >= MetaIndex || Source.Version.size() > 256) {
        return MakeError(ErrorCode::InvalidArgument, "invalid partial download");
    }
    std::unique_ptr<PartialDownload> Self(new PartialDownload());
    Self->Path = Path;
    Self->Cipher = std::move(Cipher);
    Self->VideoId = std::string(VideoId);
    Self->Source = Source;
    OutBytes.assign(static_cast<std::size_t>(Source.TotalBytes), 0);
    if (Self->Load(OutBytes)) {
        // Cut off a torn or damaged tail, then continue behind the last good record.
        const std::uint64_t Good = HeaderBytes + RecordOverhead + MetaOf(Source).size() + Self->Bytes + Self->Records * std::uint64_t{RecordOverhead};
        std::error_code Ec;
        std::filesystem::resize_file(Path, Good, Ec);
        if (!Ec) {
            Self->Out.open(Path, std::ios::binary | std::ios::app);
        }
        if (Self->Out.is_open()) {
            return Self;
        }
    }
    if (Result<void> Started = Self->StartNew(); !Started) {
        return std::unexpected(Started.error());
    }
    return Self;
}

bool PartialDownload::Load(std::vector<std::uint8_t>& OutBytes) {
    std::ifstream File(Path, std::ios::binary);
    std::array<std::uint8_t, HeaderBytes> Header{};
    if (!File || !File.read(reinterpret_cast<char*>(Header.data()), HeaderBytes)) {
        return false;
    }
    if (std::memcmp(Header.data(), "YTMP", 4) != 0 || Header[4] != FormatVersion) {
        return false;
    }
    std::memcpy(Salt.data(), Header.data() + 8, Salt.size());
    const std::uint32_t MetaLength = Header[24] | (Header[25] << 8) | (Header[26] << 16) | (static_cast<std::uint32_t>(Header[27]) << 24);
    if (MetaLength == 0 || MetaLength > MaxMetaBytes) {
        return false;
    }
    const auto OpenRecord = [&](const std::uint32_t Index, const std::size_t Length) -> std::optional<std::vector<std::uint8_t>> {
        std::vector<std::uint8_t> Record(Length + RecordOverhead);
        if (!File.read(reinterpret_cast<char*>(Record.data()), static_cast<std::streamsize>(Record.size()))) {
            return std::nullopt;
        }
        const std::span<const std::uint8_t> View(Record);
        Result<std::vector<std::uint8_t>> Plain = Cipher->Open(View.first(AesGcm::NonceBytes), AadFor(Index), View.subspan(AesGcm::NonceBytes));
        return Plain ? std::optional(std::move(*Plain)) : std::nullopt;
    };
    const std::optional<std::vector<std::uint8_t>> Meta = OpenRecord(MetaIndex, MetaLength);
    if (!Meta || !MetaMatches(*Meta, Source)) {
        return false;
    }
    while (Bytes < Source.TotalBytes) {
        const std::size_t Length = static_cast<std::size_t>(std::min<std::uint64_t>(RecordBytes, Source.TotalBytes - Bytes));
        const std::optional<std::vector<std::uint8_t>> Plain = OpenRecord(Records, Length);
        if (!Plain) {
            break; // the end, or a torn record
        }
        std::memcpy(OutBytes.data() + Bytes, Plain->data(), Plain->size());
        Bytes += Plain->size();
        ++Records;
    }
    return true;
}

Result<void> PartialDownload::StartNew() {
    Out.close();
    Out.clear();
    Records = 0;
    Bytes = 0;
    const Result<std::vector<std::uint8_t>> Random = AesGcm::RandomBytes(Salt.size());
    if (!Random) {
        return std::unexpected(Random.error());
    }
    std::copy(Random->begin(), Random->end(), Salt.begin());
    const std::vector<std::uint8_t> Meta = MetaOf(Source);
    const Result<std::vector<std::uint8_t>> Record = Seal(MetaIndex, Meta);
    if (!Record) {
        return std::unexpected(Record.error());
    }
    std::array<std::uint8_t, HeaderBytes> Header{};
    std::memcpy(Header.data(), "YTMP", 4);
    Header[4] = FormatVersion;
    std::memcpy(Header.data() + 8, Salt.data(), Salt.size());
    for (std::size_t I = 0; I < 4; ++I) {
        Header[24 + I] = static_cast<std::uint8_t>(Meta.size() >> (8 * I));
    }
    Out.open(Path, std::ios::binary | std::ios::trunc);
    Out.write(reinterpret_cast<const char*>(Header.data()), HeaderBytes);
    Out.write(reinterpret_cast<const char*>(Record->data()), static_cast<std::streamsize>(Record->size()));
    Out.flush();
    if (!Out) {
        return MakeError(ErrorCode::IoError, "cannot write the partial download");
    }
    return {};
}

Result<void> PartialDownload::Restart() {
    return StartNew();
}

Result<void> PartialDownload::Append(const std::span<const std::uint8_t> Plain) {
    const std::uint64_t Expected = std::min<std::uint64_t>(RecordBytes, Source.TotalBytes - Bytes);
    if (Plain.size() != Expected || Plain.empty()) {
        return MakeError(ErrorCode::InvalidArgument, "a partial download record has the wrong size");
    }
    const Result<std::vector<std::uint8_t>> Record = Seal(Records, Plain);
    if (!Record) {
        return std::unexpected(Record.error());
    }
    Out.write(reinterpret_cast<const char*>(Record->data()), static_cast<std::streamsize>(Record->size()));
    Out.flush();
    if (!Out) {
        return MakeError(ErrorCode::IoError, "cannot write the partial download (is the storage full?)");
    }
    ++Records;
    Bytes += Plain.size();
    return {};
}

} // namespace unsignedhx
