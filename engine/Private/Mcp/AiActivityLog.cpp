#include "engine/Public/Mcp/AiActivityLog.h"

#include <chrono>

namespace unsignedhx {

std::uint64_t AiActivityLog::Add(AiActivityEntry Entry) {
    std::uint64_t Id = 0;
    {
        std::scoped_lock Lock(Mutex);
        Id = NextId++;
        Entry.Id = Id;
        if (Entry.AtUtc == 0) {
            Entry.AtUtc = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        }
        Entries.push_back(std::move(Entry));
        while (Entries.size() > Capacity) {
            Entries.pop_front();
        }
    }
    Changed();
    return Id;
}

std::vector<AiActivityEntry> AiActivityLog::List() const {
    std::scoped_lock Lock(Mutex);
    return {Entries.begin(), Entries.end()};
}

bool AiActivityLog::MarkUndone(const std::uint64_t Id) {
    bool bFound = false;
    {
        std::scoped_lock Lock(Mutex);
        for (AiActivityEntry& E : Entries) {
            if (E.Id == Id) {
                E.bUndone = true;
                E.bUndoable = false;
                bFound = true;
            }
        }
    }
    if (bFound) {
        Changed();
    }
    return bFound;
}

bool AiActivityLog::MarkNotUndoable(const std::uint64_t Id) {
    bool bChanged = false;
    {
        std::scoped_lock Lock(Mutex);
        for (AiActivityEntry& E : Entries) {
            if (E.Id == Id && E.bUndoable) {
                E.bUndoable = false;
                bChanged = true;
            }
        }
    }
    if (bChanged) {
        Changed();
    }
    return bChanged;
}

void AiActivityLog::Clear() {
    {
        std::scoped_lock Lock(Mutex);
        Entries.clear();
    }
    Changed();
}

void AiActivityLog::SetOnChanged(std::function<void()> Callback) {
    std::scoped_lock Lock(Mutex);
    OnChanged = std::move(Callback);
}

void AiActivityLog::Changed() {
    std::function<void()> Callback;
    {
        std::scoped_lock Lock(Mutex);
        Callback = OnChanged;
    }
    if (Callback) {
        Callback();
    }
}

} // namespace unsignedhx
