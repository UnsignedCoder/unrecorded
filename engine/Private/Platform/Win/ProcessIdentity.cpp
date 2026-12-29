#include "engine/Public/Platform/Win/ProcessIdentity.h"

#include <windows.h>
#include <sddl.h>
#include <softpub.h>
#include <tlhelp32.h>
#include <wincrypt.h>
#include <wintrust.h>

#include <vector>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "wintrust.lib")
#pragma comment(lib, "crypt32.lib")

namespace unsignedhx::ProcessInfo {

namespace {
    std::uint64_t ToTicks(const FILETIME& Time) { return (static_cast<std::uint64_t>(Time.dwHighDateTime) << 32) | Time.dwLowDateTime; }

    std::wstring TokenUserSid(HANDLE Process) {
        HANDLE Token = nullptr;
        if (!OpenProcessToken(Process, TOKEN_QUERY, &Token)) {
            return {};
        }
        DWORD Size = 0;
        GetTokenInformation(Token, TokenUser, nullptr, 0, &Size);
        std::vector<std::byte> Buffer(Size);
        std::wstring Out;
        if (Size > 0 && GetTokenInformation(Token, TokenUser, Buffer.data(), Size, &Size)) {
            LPWSTR Text = nullptr;
            if (ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(Buffer.data())->User.Sid, &Text)) {
                Out = Text;
                LocalFree(Text);
            }
        }
        CloseHandle(Token);
        return Out;
    }

    std::wstring LongPath(const std::wstring& Path) {
        std::wstring Out(32768, L'\0');
        const DWORD N = GetLongPathNameW(Path.c_str(), Out.data(), static_cast<DWORD>(Out.size()));
        if (N == 0 || N >= Out.size()) {
            return Path;
        }
        Out.resize(N);
        return Out;
    }
} // namespace

std::optional<ProcessIdentity> Identify(const std::uint32_t ProcessId) {
    HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ProcessId);
    if (!Process) {
        return std::nullopt;
    }
    ProcessIdentity Out;
    Out.ProcessId = ProcessId;
    std::wstring Path(32768, L'\0');
    DWORD Size = static_cast<DWORD>(Path.size());
    if (QueryFullProcessImageNameW(Process, 0, Path.data(), &Size)) {
        Path.resize(Size);
        Out.ImagePath = Path;
    }
    DWORD Session = 0;
    if (ProcessIdToSessionId(ProcessId, &Session)) {
        Out.SessionId = Session;
    }
    FILETIME Created{}, Exited{}, Kernel{}, User{};
    if (GetProcessTimes(Process, &Created, &Exited, &Kernel, &User)) {
        Out.CreationTime = ToTicks(Created);
    }
    Out.UserSid = TokenUserSid(Process);
    CloseHandle(Process);
    if (Out.ImagePath.empty()) {
        return std::nullopt;
    }
    return Out;
}

std::optional<ProcessIdentity> Parent(const ProcessIdentity& Child) {
    HANDLE Snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (Snapshot == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    PROCESSENTRY32W Entry{};
    Entry.dwSize = sizeof(Entry);
    DWORD ParentId = 0;
    bool bFound = false;
    for (BOOL bMore = Process32FirstW(Snapshot, &Entry); bMore; bMore = Process32NextW(Snapshot, &Entry)) {
        if (Entry.th32ProcessID == Child.ProcessId) {
            ParentId = Entry.th32ParentProcessID;
            bFound = true;
            break;
        }
    }
    CloseHandle(Snapshot);
    if (!bFound || ParentId == 0) {
        return std::nullopt;
    }
    std::optional<ProcessIdentity> P = Identify(ParentId);
    // A parent created after the child is a different process that reused the id.
    if (!P || (Child.CreationTime != 0 && P->CreationTime > Child.CreationTime)) {
        return std::nullopt;
    }
    return P;
}

ProcessIdentity Self() {
    std::optional<ProcessIdentity> Me = Identify(GetCurrentProcessId());
    if (Me) {
        return *Me;
    }
    ProcessIdentity Out;
    Out.ProcessId = GetCurrentProcessId();
    return Out;
}

SignerInfo VerifySigner(const std::wstring& FilePath) {
    SignerInfo Out;
    WINTRUST_FILE_INFO File{};
    File.cbStruct = sizeof(File);
    File.pcwszFilePath = FilePath.c_str();
    WINTRUST_DATA Data{};
    Data.cbStruct = sizeof(Data);
    Data.dwUIChoice = WTD_UI_NONE;
    // No network revocation fetch: the check must work offline and never block the shim. The
    // signer is pinned by thumbprint anyway (ADR-0114).
    Data.fdwRevocationChecks = WTD_REVOKE_NONE;
    Data.dwUnionChoice = WTD_CHOICE_FILE;
    Data.pFile = &File;
    Data.dwStateAction = WTD_STATEACTION_VERIFY;
    Data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_DISABLE_MD2_MD4;
    GUID Action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG Status = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &Action, &Data);
    if (Status == ERROR_SUCCESS) {
        if (CRYPT_PROVIDER_DATA* Provider = WTHelperProvDataFromStateData(Data.hWVTStateData)) {
            if (CRYPT_PROVIDER_SGNR* Signer = WTHelperGetProvSignerFromChain(Provider, 0, FALSE, 0); Signer && Signer->csCertChain > 0) {
                PCCERT_CONTEXT Leaf = Signer->pasCertChain[0].pCert;
                wchar_t Name[512] = {};
                CertGetNameStringW(Leaf, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, Name, 512);
                Out.Subject = ToUtf8(Name);
                BYTE Hash[20] = {};
                DWORD HashSize = sizeof(Hash);
                if (CertGetCertificateContextProperty(Leaf, CERT_SHA1_HASH_PROP_ID, Hash, &HashSize)) {
                    static constexpr char Digits[] = "0123456789abcdef";
                    for (DWORD I = 0; I < HashSize; ++I) {
                        Out.Thumbprint += Digits[Hash[I] >> 4];
                        Out.Thumbprint += Digits[Hash[I] & 0xF];
                    }
                }
                Out.bVerified = !Out.Thumbprint.empty();
            }
        }
    }
    Data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &Action, &Data);
    return Out;
}

bool SamePath(const std::wstring& A, const std::wstring& B) {
    const std::wstring La = LongPath(A);
    const std::wstring Lb = LongPath(B);
    return CompareStringOrdinal(La.c_str(), static_cast<int>(La.size()), Lb.c_str(), static_cast<int>(Lb.size()), TRUE) == CSTR_EQUAL;
}

std::wstring FileName(const std::wstring& Path) {
    const std::size_t Slash = Path.find_last_of(L"\\/");
    return Slash == std::wstring::npos ? Path : Path.substr(Slash + 1);
}

std::wstring Directory(const std::wstring& Path) {
    const std::size_t Slash = Path.find_last_of(L"\\/");
    return Slash == std::wstring::npos ? std::wstring{} : Path.substr(0, Slash);
}

std::string ToUtf8(const std::wstring& Text) {
    if (Text.empty()) {
        return {};
    }
    const int N = WideCharToMultiByte(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0, nullptr, nullptr);
    std::string Out(static_cast<std::size_t>(N), '\0');
    WideCharToMultiByte(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), N, nullptr, nullptr);
    return Out;
}

std::wstring FromUtf8(const std::string& Text) {
    if (Text.empty()) {
        return {};
    }
    const int N = MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0);
    std::wstring Out(static_cast<std::size_t>(N), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), N);
    return Out;
}

} // namespace unsignedhx::ProcessInfo
