#include "SettingsStore.h"
#include "WinFs.h"
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <shlobj.h>
#include <wtsapi32.h>
#include <atomic>
#include <mutex>
#include <vector>

namespace tv::settings {
namespace {

std::mutex gSettingsMutex;

bool isRunningAsSystem() {
    SID_IDENTIFIER_AUTHORITY ntAuth = SECURITY_NT_AUTHORITY;
    PSID sysSid = nullptr;
    if (!AllocateAndInitializeSid(&ntAuth, 1, SECURITY_LOCAL_SYSTEM_RID, 0, 0, 0, 0, 0, 0, 0, &sysSid))
        return false;
    BOOL isMember = FALSE;
    CheckTokenMembership(nullptr, sysSid, &isMember);
    FreeSid(sysSid);
    return isMember != FALSE;
}

std::wstring knownFolderPath(REFKNOWNFOLDERID id, HANDLE token = nullptr) {
    PWSTR p = nullptr;
    HRESULT hr = SHGetKnownFolderPath(id, 0, token, &p);
    if (FAILED(hr) || !p)
        return {};
    std::wstring dir(p);
    CoTaskMemFree(p);
    return fs::join(fs::join(dir, L"TailRemote"), L"settings.json");
}

// Resolves the logged-in user's LocalAppData settings path even when running as SYSTEM
// (used for one-time migration into ProgramData).
std::wstring legacyUserSettingsPath() {
    if (!isRunningAsSystem()) {
        return knownFolderPath(FOLDERID_LocalAppData, nullptr);
    }
    HANDLE userToken = nullptr;
    DWORD sessionId = WTSGetActiveConsoleSessionId();
    if (sessionId != 0xFFFFFFFF && WTSQueryUserToken(sessionId, &userToken)) {
        auto path = knownFolderPath(FOLDERID_LocalAppData, userToken);
        CloseHandle(userToken);
        return path;
    }
    return {};
}

bool isRunningAsAdmins() {
    SID_IDENTIFIER_AUTHORITY ntAuth = SECURITY_NT_AUTHORITY;
    PSID adminsSid = nullptr;
    if (!AllocateAndInitializeSid(&ntAuth, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                                  0, 0, 0, 0, 0, 0, &adminsSid))
        return false;
    BOOL isMember = FALSE;
    CheckTokenMembership(nullptr, adminsSid, &isMember);
    FreeSid(adminsSid);
    return isMember != FALSE;
}

std::vector<BYTE> tokenUserSidBytes(HANDLE token) {
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (size == 0) return {};
    std::vector<BYTE> buf(size);
    if (!GetTokenInformation(token, TokenUser, buf.data(), size, &size)) return {};
    const auto* user = reinterpret_cast<const TOKEN_USER*>(buf.data());
    if (!user->User.Sid || !IsValidSid(user->User.Sid)) return {};
    const DWORD sidLen = GetLengthSid(user->User.Sid);
    std::vector<BYTE> sid(sidLen);
    if (!CopySid(sidLen, sid.data(), user->User.Sid)) return {};
    return sid;
}

std::wstring sidToString(PSID sid) {
    if (!sid || !IsValidSid(sid)) return {};
    LPWSTR sidStr = nullptr;
    if (!ConvertSidToStringSidW(sid, &sidStr) || !sidStr) return {};
    std::wstring out(sidStr);
    LocalFree(sidStr);
    return out;
}

std::vector<BYTE> authorizedUserSidBytes() {
    if (!isRunningAsSystem()) {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
        auto sid = tokenUserSidBytes(token);
        CloseHandle(token);
        return sid;
    }
    HANDLE userToken = nullptr;
    DWORD sessionId = WTSGetActiveConsoleSessionId();
    if (sessionId != 0xFFFFFFFF && WTSQueryUserToken(sessionId, &userToken)) {
        auto sid = tokenUserSidBytes(userToken);
        CloseHandle(userToken);
        return sid;
    }
    return {};
}

std::wstring buildPrivateSddl(bool isDirectory) {
    std::wstring sddl = isDirectory
        ? L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"
        : L"D:P(A;;FA;;;SY)(A;;FA;;;BA)";
    auto userSidBytes = authorizedUserSidBytes();
    const std::wstring userSid = userSidBytes.empty() ? L"" : sidToString(userSidBytes.data());
    if (!userSid.empty() && userSid != L"S-1-5-18") {
        sddl += isDirectory
            ? (L"(A;OICI;0x1301bf;;;" + userSid + L")")
            : (L"(A;;0x1301bf;;;" + userSid + L")");
    }
    return sddl;
}

bool isPathReparsePoint(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

bool isTrustedSid(PSID sid, const std::vector<BYTE>& authorizedUserSid) {
    if (!sid || !IsValidSid(sid)) return false;
    if (IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid)) {
        return true;
    }
    if (!authorizedUserSid.empty() && EqualSid(sid, const_cast<BYTE*>(authorizedUserSid.data()))) {
        return true;
    }
    return false;
}

bool verifyHandleSecurity(HANDLE handle, const std::vector<BYTE>& authorizedUserSid) {
    PSID ownerSid = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetSecurityInfo(handle, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                        &ownerSid, nullptr, &dacl, nullptr, &sd) != ERROR_SUCCESS || !sd) {
        return false;
    }
    struct SdGuard { PSECURITY_DESCRIPTOR p; ~SdGuard() { if (p) LocalFree(p); } } guard{sd};

    if (!isTrustedSid(ownerSid, authorizedUserSid)) {
        return false;
    }
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(sd, &control, &revision) || (control & SE_DACL_PROTECTED) == 0) {
        return false;
    }
    if (!dacl) {
        return false;
    }
    ACL_SIZE_INFORMATION aclInfo{};
    if (!GetAclInformation(dacl, &aclInfo, sizeof(aclInfo), AclSizeInformation)) {
        return false;
    }
    constexpr DWORD kWriteMask = FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES |
                                 WRITE_DAC | WRITE_OWNER | DELETE | GENERIC_WRITE | GENERIC_ALL;
    for (DWORD i = 0; i < aclInfo.AceCount; ++i) {
        LPVOID acePtr = nullptr;
        if (!GetAce(dacl, i, &acePtr) || !acePtr) return false;
        const auto* hdr = static_cast<const ACE_HEADER*>(acePtr);
        if (hdr->AceType == ACCESS_ALLOWED_ACE_TYPE) {
            const auto* allow = static_cast<const ACCESS_ALLOWED_ACE*>(acePtr);
            if ((allow->Mask & kWriteMask) != 0) {
                PSID aceSid = reinterpret_cast<PSID>(const_cast<DWORD*>(&allow->SidStart));
                if (!isTrustedSid(aceSid, authorizedUserSid)) {
                    return false;
                }
            }
        }
    }
    return true;
}

bool securePathHandle(const std::wstring& path, bool isDirectory) {
    if (path.empty()) return false;
    const bool elevated = isRunningAsSystem() || isRunningAsAdmins();
    const DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT | (isDirectory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL);
    const DWORD desired = READ_CONTROL | WRITE_DAC | (elevated ? WRITE_OWNER : 0u);
    HANDLE h = CreateFileW(path.c_str(), desired, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, flags, nullptr);
    bool canModify = (h != INVALID_HANDLE_VALUE);
    if (!canModify) {
        if (GetLastError() != ERROR_ACCESS_DENIED) return false;
        h = CreateFileW(path.c_str(), READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, flags, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
    }
    struct HandleGuard { HANDLE h; ~HandleGuard() { CloseHandle(h); } } guard{h};

    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return false;
    }
    const bool actualDir = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (actualDir != isDirectory) {
        return false;
    }

    const auto userSidBytes = authorizedUserSidBytes();
    if (!canModify) {
        return verifyHandleSecurity(h, userSidBytes);
    }

    const std::wstring sddl = buildPrivateSddl(isDirectory);
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr) || !sd) {
        return false;
    }
    struct SdGuard { PSECURITY_DESCRIPTOR p; ~SdGuard() { if (p) LocalFree(p); } } sdGuard{sd};

    PACL dacl = nullptr;
    BOOL present = FALSE, defaulted = FALSE;
    if (!GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted) || !present || !dacl) {
        return false;
    }

    PSID adminsSid = nullptr;
    struct SidGuard { PSID s; ~SidGuard() { if (s) FreeSid(s); } } adminsGuard{nullptr};
    SECURITY_INFORMATION secInfo = DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION;
    if (elevated) {
        SID_IDENTIFIER_AUTHORITY ntAuth = SECURITY_NT_AUTHORITY;
        if (!AllocateAndInitializeSid(&ntAuth, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                                      0, 0, 0, 0, 0, 0, &adminsSid)) {
            return false;
        }
        adminsGuard.s = adminsSid;
        secInfo |= OWNER_SECURITY_INFORMATION;
    }

    if (SetSecurityInfo(h, SE_FILE_OBJECT, secInfo, elevated ? adminsSid : nullptr, nullptr, dacl, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    return verifyHandleSecurity(h, userSidBytes);
}

bool createPrivateDirectory(const std::wstring& dir) {
    if (dir.empty()) return false;
    const std::wstring sddl = buildPrivateSddl(true);
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr) || !sd) {
        return false;
    }
    struct SdGuard { PSECURITY_DESCRIPTOR p; ~SdGuard() { if (p) LocalFree(p); } } sdGuard{sd};

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = sd;
    sa.bInheritHandle = FALSE;
    if (CreateDirectoryW(dir.c_str(), &sa) || GetLastError() == ERROR_ALREADY_EXISTS) {
        return true;
    }
    auto grandParent = fs::parentPath(dir);
    if (!grandParent.empty() && grandParent != dir) {
        bool created = false;
        fs::createDirectories(grandParent, &created);
    }
    return CreateDirectoryW(dir.c_str(), &sa) || GetLastError() == ERROR_ALREADY_EXISTS;
}

bool ensurePrivateMachineDirAcl(const std::wstring& dir, const std::wstring& filePath) {
    if (!securePathHandle(dir, true)) {
        return false;
    }
    if (!filePath.empty() && GetFileAttributesW(filePath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        if (!securePathHandle(filePath, false)) {
            return false;
        }
    }
    return true;
}

std::wstring resolveSettingsPath() {
    return knownFolderPath(FOLDERID_ProgramData, nullptr);
}

std::string readFileBytes(const std::wstring& path) {
    if (path.empty()) return {};
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    struct HandleGuard { HANDLE h; ~HandleGuard() { CloseHandle(h); } } guard{f};
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(f, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        return {};
    }
    LARGE_INTEGER sz{};
    std::string out;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && sz.QuadPart <= 16 * 1024 * 1024) {
        out.resize(static_cast<size_t>(sz.QuadPart));
        size_t done = 0;
        while (done < out.size()) {
            DWORD got = 0;
            DWORD want = static_cast<DWORD>(std::min<size_t>(out.size() - done, 1024u * 1024u));
            if (!ReadFile(f, out.data() + done, want, &got, nullptr) || got == 0) {
                out.resize(done);
                break;
            }
            done += got;
        }
    }
    return out;
}

std::string readSettingsBytes(const std::wstring& primary) {
    auto text = readFileBytes(primary);
    if (!text.empty()) return text;
    // One-time read fallback when migrating an older LocalAppData config into ProgramData.
    return readFileBytes(legacyUserSettingsPath());
}

} // namespace

JsonDoc read() {
    std::lock_guard lock(gSettingsMutex);
    auto path = resolveSettingsPath();
    if (!path.empty()) {
        auto parent = fs::parentPath(path);
        if (isPathReparsePoint(parent) || isPathReparsePoint(path)) {
            return JsonDoc::parse("{}");
        }
        if (GetFileAttributesW(parent.c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (!ensurePrivateMachineDirAcl(parent, path)) {
                return JsonDoc::parse("{}");
            }
        }
    }
    auto text = readSettingsBytes(path);
    auto doc = JsonDoc::parse(text);
    if (doc.isObject()) return doc;
    return JsonDoc::parse("{}");
}

bool update(const std::function<void(MutJsonVal)>& mutate, std::string* err) {
    std::lock_guard lock(gSettingsMutex);
    auto path = resolveSettingsPath();
    if (path.empty()) {
        if (err) *err = "Could not resolve settings directory";
        return false;
    }
    auto parent = fs::parentPath(path);
    if (isPathReparsePoint(parent) || isPathReparsePoint(path)) {
        if (err) *err = "Invalid settings path";
        return false;
    }
    if (!createPrivateDirectory(parent) || !ensurePrivateMachineDirAcl(parent, path)) {
        if (err) *err = "Could not secure settings directory";
        return false;
    }
    auto doc = MutJsonDoc::parseObjectOrEmpty(readSettingsBytes(path));
    mutate(doc.root());
    std::wstring tmp;
    HANDLE f = INVALID_HANDLE_VALUE;
    static std::atomic<uint64_t> tmpSeq{0};
    for (int attempt = 0; attempt < 8; ++attempt) {
        const uint64_t seq = tmpSeq.fetch_add(1, std::memory_order_relaxed);
        tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
              std::to_wstring(GetCurrentThreadId()) + L"." + std::to_wstring(seq) + L".tmp";
        f = CreateFileW(
            tmp.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
            nullptr);
        if (f != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS) break;
    }
    if (f == INVALID_HANDLE_VALUE) {
        if (err) *err = "Could not write settings file";
        return false;
    }
    {
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(f, &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
            CloseHandle(f);
            fs::removePath(tmp);
            if (err) *err = "Invalid temporary settings file";
            return false;
        }
        std::string payload = doc.dump(true);
        payload.push_back('\n');
        size_t done = 0;
        bool ok = true;
        while (done < payload.size()) {
            DWORD written = 0;
            DWORD want = static_cast<DWORD>(std::min<size_t>(payload.size() - done, 1024u * 1024u));
            if (!WriteFile(f, payload.data() + done, want, &written, nullptr) || written == 0) {
                ok = false;
                break;
            }
            done += written;
        }
        if (ok) {
            FlushFileBuffers(f);
        }
        CloseHandle(f);
        if (!ok) {
            fs::removePath(tmp);
            if (err) *err = "Could not flush settings file";
            return false;
        }
    }
    if (isPathReparsePoint(path)) {
        fs::removePath(tmp);
        if (err) *err = "Invalid settings path";
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::removePath(tmp);
        if (err) *err = "Could not replace settings file";
        return false;
    }
    if (!securePathHandle(path, false)) {
        if (err) *err = "Could not secure settings file";
        return false;
    }
    return true;
}

} // namespace tv::settings
