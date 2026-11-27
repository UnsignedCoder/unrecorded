#include "engine/Public/Diagnostics/ZipWriter.h"

#include <array>
#include <limits>

namespace unsignedhx {

namespace {
    void Put16(std::string& Out, const std::uint16_t Value) {
        Out.push_back(static_cast<char>(Value & 0xFF));
        Out.push_back(static_cast<char>((Value >> 8) & 0xFF));
    }

    void Put32(std::string& Out, const std::uint32_t Value) {
        Put16(Out, static_cast<std::uint16_t>(Value & 0xFFFF));
        Put16(Out, static_cast<std::uint16_t>(Value >> 16));
    }

    /** Version 2.0 (stored entries with directories) and UTF-8 names. */
    constexpr std::uint16_t VersionNeeded = 20;
    constexpr std::uint16_t Utf8Flag = 1u << 11;
    constexpr std::uint32_t Limit = std::numeric_limits<std::uint32_t>::max();
} // namespace

ZipWriter::ZipWriter(const std::uint16_t DosTime, const std::uint16_t DosDate) : Time(DosTime), Date(DosDate) {}

std::uint32_t ZipWriter::Crc32(const std::string_view Data) {
    static const std::array<std::uint32_t, 256> Table = [] {
        std::array<std::uint32_t, 256> Out{};
        for (std::uint32_t Index = 0; Index < 256; ++Index) {
            std::uint32_t Value = Index;
            for (int Bit = 0; Bit < 8; ++Bit) {
                Value = (Value & 1u) ? 0xEDB88320u ^ (Value >> 1) : Value >> 1;
            }
            Out[Index] = Value;
        }
        return Out;
    }();
    std::uint32_t Crc = 0xFFFFFFFFu;
    for (const char Character : Data) {
        Crc = Table[(Crc ^ static_cast<std::uint8_t>(Character)) & 0xFFu] ^ (Crc >> 8);
    }
    return Crc ^ 0xFFFFFFFFu;
}

Result<void> ZipWriter::Add(const std::string_view Name, const std::string_view Data) {
    if (bFinished) {
        return MakeError(ErrorCode::InvalidState, "the archive is already finished");
    }
    const bool bUnsafe = Name.empty() || Name.size() > 255 || Name.front() == '/' || Name.find('\\') != std::string_view::npos ||
                         Name.find(':') != std::string_view::npos || Name == ".." || Name.starts_with("../") || Name.ends_with("/..") ||
                         Name.find("/../") != std::string_view::npos || Name.back() == '/';
    if (bUnsafe) {
        return MakeError(ErrorCode::InvalidArgument, "unsafe name inside the archive");
    }
    for (const Entry& Existing : Entries) {
        if (Existing.Name == Name) {
            return MakeError(ErrorCode::InvalidArgument, "duplicate name inside the archive");
        }
    }
    if (Entries.size() >= 0xFFFF || Data.size() >= Limit || Archive.size() + Data.size() + 30 + Name.size() >= Limit) {
        return MakeError(ErrorCode::InvalidArgument, "the archive would need ZIP64");
    }
    Entry Added{std::string(Name), Crc32(Data), static_cast<std::uint32_t>(Data.size()), static_cast<std::uint32_t>(Archive.size())};
    Put32(Archive, 0x04034b50u); // local file header
    Put16(Archive, VersionNeeded);
    Put16(Archive, Utf8Flag);
    Put16(Archive, 0); // stored
    Put16(Archive, Time);
    Put16(Archive, Date);
    Put32(Archive, Added.Crc);
    Put32(Archive, Added.Size);
    Put32(Archive, Added.Size);
    Put16(Archive, static_cast<std::uint16_t>(Name.size()));
    Put16(Archive, 0); // no extra field
    Archive.append(Name);
    Archive.append(Data);
    Entries.push_back(std::move(Added));
    return {};
}

Result<std::string> ZipWriter::Finish() {
    if (bFinished) {
        return MakeError(ErrorCode::InvalidState, "the archive is already finished");
    }
    bFinished = true;
    const std::uint32_t DirectoryOffset = static_cast<std::uint32_t>(Archive.size());
    for (const Entry& Item : Entries) {
        Put32(Archive, 0x02014b50u); // central directory header
        Put16(Archive, VersionNeeded); // made by: MS-DOS/FAT attributes, 2.0
        Put16(Archive, VersionNeeded);
        Put16(Archive, Utf8Flag);
        Put16(Archive, 0);
        Put16(Archive, Time);
        Put16(Archive, Date);
        Put32(Archive, Item.Crc);
        Put32(Archive, Item.Size);
        Put32(Archive, Item.Size);
        Put16(Archive, static_cast<std::uint16_t>(Item.Name.size()));
        Put16(Archive, 0); // extra
        Put16(Archive, 0); // comment
        Put16(Archive, 0); // disk
        Put16(Archive, 0); // internal attributes
        Put32(Archive, 0); // external attributes
        Put32(Archive, Item.Offset);
        Archive.append(Item.Name);
    }
    if (Archive.size() >= Limit) {
        return MakeError(ErrorCode::InvalidArgument, "the archive would need ZIP64");
    }
    const std::uint32_t DirectorySize = static_cast<std::uint32_t>(Archive.size()) - DirectoryOffset;
    Put32(Archive, 0x06054b50u); // end of central directory
    Put16(Archive, 0);
    Put16(Archive, 0);
    Put16(Archive, static_cast<std::uint16_t>(Entries.size()));
    Put16(Archive, static_cast<std::uint16_t>(Entries.size()));
    Put32(Archive, DirectorySize);
    Put32(Archive, DirectoryOffset);
    Put16(Archive, 0); // comment length
    return std::move(Archive);
}

} // namespace unsignedhx
