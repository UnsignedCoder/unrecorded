#include "engine/Public/Audio/ByteSource.h"

namespace unsignedhx {

FileByteSource::FileByteSource(const std::filesystem::path& Path) : File(Path, std::ios::binary) {
    std::error_code Ec;
    FileSize = std::filesystem::file_size(Path, Ec);
    if (Ec) {
        FileSize = 0;
    }
}

Result<std::size_t> FileByteSource::ReadAt(const std::uint64_t Offset, const std::span<std::byte> Out) {
    std::scoped_lock Lock(Mutex);
    if (!File.is_open()) {
        return MakeError(ErrorCode::IoError, "file not open");
    }
    if (Offset >= FileSize) {
        return std::size_t{0};
    }
    File.clear();
    File.seekg(static_cast<std::streamoff>(Offset));
    File.read(reinterpret_cast<char*>(Out.data()), static_cast<std::streamsize>(Out.size()));
    return static_cast<std::size_t>(File.gcount());
}

} // namespace unsignedhx
