#include "app/Public/Bridge/EngineBridge.h"

#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/Version.h"

namespace unsignedhx {

EngineBridge::EngineBridge(QObject* Parent) : QObject(Parent) {}

QString EngineBridge::GetEngineVersion() const {
    return QString::fromUtf8(EngineVersion);
}

QString EngineBridge::GetLogsDirectory() const {
    return QString::fromStdWString(Paths::GetLogsDir().wstring());
}

} // namespace unsignedhx
