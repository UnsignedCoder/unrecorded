#include "app/Public/Platform/LaunchArguments.h"

#include "app/Public/Platform/LinkRouter.h"

namespace unsignedhx {

Result<LaunchArguments> LaunchArguments::Parse(const QStringList& Args) {
    LaunchArguments Out;
    if (Args.isEmpty()) {
        return Out;
    }
    if (Args.size() == 1 && Args.first() == QLatin1String(AutostartFlag)) {
        Out.bAutostart = true;
        return Out;
    }
    if (Args.first() != QLatin1String(UrlFlag)) {
        return MakeError(ErrorCode::InvalidArgument, "unknown command-line argument");
    }
    if (Args.size() < 2) {
        return MakeError(ErrorCode::InvalidArgument, "--url needs a link");
    }
    if (Args.size() > 2) {
        // "exe" --url "unrecorded://x" --flag: the quoting was broken out of. Refuse all of it.
        return MakeError(ErrorCode::InvalidArgument, "arguments after the --url link are refused");
    }
    const QString& Link = Args.at(1);
    if (Link.isEmpty() || Link.startsWith(u'-')) {
        return MakeError(ErrorCode::InvalidArgument, "--url needs a link, not a flag");
    }
    if (Link.size() > LinkRouter::MaxLinkLength) {
        return MakeError(ErrorCode::InvalidArgument, "link too long");
    }
    Out.Url = Link;
    return Out;
}

QStringList LaunchArguments::ToArgs() const {
    if (!Url.isEmpty()) {
        return {QLatin1String(UrlFlag), Url};
    }
    if (bAutostart) {
        return {QLatin1String(AutostartFlag)};
    }
    return {};
}

QString LaunchArguments::ProtocolCommand(const QString& ExePath) {
    return QStringLiteral("\"%1\" %2 \"%3\"").arg(ExePath, QLatin1String(UrlFlag), QStringLiteral("%1"));
}

QString LaunchArguments::AutostartCommand(const QString& ExePath) {
    return QStringLiteral("\"%1\" %2").arg(ExePath, QLatin1String(AutostartFlag));
}

} // namespace unsignedhx
