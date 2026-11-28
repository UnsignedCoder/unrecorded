#include "engine/Public/Core/IdentityBoundFile.h"

#include <cstdint>
#include <span>

#include "engine/Public/Core/AtomicFile.h"

namespace unsignedhx {

std::filesystem::path IdentityBoundFile::GetPath() const {
    std::scoped_lock Lock(Mutex);
    return Path;
}

void IdentityBoundFile::Rebind(std::filesystem::path File, const std::function<void(const std::filesystem::path&)>& Switch) {
    std::scoped_lock Lock(Mutex);
    Path = std::move(File);
    if (Switch) {
        Switch(Path);
    }
}

Result<void> IdentityBoundFile::Write(const std::function<std::string()>& Produce) {
    std::scoped_lock Lock(Mutex);
    if (Path.empty() || !Produce) {
        return {};
    }
    const std::string Text = Produce();
    return WriteFileAtomic(Path, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
}

} // namespace unsignedhx
