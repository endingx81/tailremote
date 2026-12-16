#include "InstallerInternal.h"
#include "LzmaBcj.h"
#include "TarUnpack.h"
#include "WinFs.h"
#include <windows.h>
#include <cstdint>
#include <utility>
#include <vector>

namespace installer {
namespace fs = tv::fs;
constexpr int kPayloadResId = 201;

bool extractProtectedPayloadFromSetupExe(const std::wstring &setupExePath,
                                         std::wstring &stageDirOut,
                                         std::wstring &errOut,
                                         DWORD *winErrOut) {
    if (winErrOut) *winErrOut = 0;
    HMODULE mod = LoadLibraryExW(setupExePath.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
    if (!mod) {
        DWORD err = GetLastError();
        if (winErrOut) *winErrOut = err;
        errOut = L"Could not open the installer package.";
        return false;
    }
    struct ModuleGuard {
        HMODULE h = nullptr;
        ~ModuleGuard() { if (h) FreeLibrary(h); }
    } modGuard{mod};
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(kPayloadResId), RT_RCDATA);
    HGLOBAL loaded = res ? LoadResource(mod, res) : nullptr;
    DWORD resSize = res ? SizeofResource(mod, res) : 0;
    const void *resData = loaded ? LockResource(loaded) : nullptr;
    if (!resData || resSize == 0) {
        errOut = L"Could not unpack the installer files.";
        return false;
    }

    TrLzmaHeader hdr{};
    if (!TrLzmaParseHeader(static_cast<const uint8_t *>(resData), resSize, &hdr)) {
        errOut = L"Could not unpack the installer files.";
        return false;
    }
    std::vector<uint8_t> tarData(static_cast<size_t>(hdr.uncompressedSize));
    std::vector<uint16_t> probs((hdr.probsBytes + 1u) / sizeof(uint16_t));
    int okDecomp = TrLzmaBcjDecode(static_cast<const uint8_t *>(resData), resSize,
                                   tarData.data(), tarData.size(),
                                   probs.data(), probs.size() * sizeof(uint16_t));
    FreeLibrary(modGuard.h);
    modGuard.h = nullptr;
    if (!okDecomp) {
        errOut = L"Could not unpack the installer files.";
        return false;
    }
    SIZE_T actualSize = tarData.size();

    std::wstring tmp = fs::tempDirectory();
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    uint64_t nonce = (static_cast<uint64_t>(GetCurrentProcessId()) << 32) ^
                     static_cast<uint64_t>(qpc.QuadPart) ^ static_cast<uint64_t>(GetTickCount64());
    std::wstring stageDir;
    bool created = false;
    DWORD createErr = 0;
    for (uint64_t attempt = 0; attempt < 32; ++attempt) {
        stageDir = fs::join(tmp, L"TailRemote-elev-" + std::to_wstring(nonce + attempt * 0x9E3779B97F4A7C15ULL));
        if (CreateDirectoryW(stageDir.c_str(), nullptr)) {
            created = true;
            break;
        }
        createErr = GetLastError();
        if (createErr != ERROR_ALREADY_EXISTS) break;
    }
    if (!created) {
        if (winErrOut) *winErrOut = createErr;
        errOut = L"Could not prepare the install folder.";
        return false;
    }
    if (!hardenInstallDirAcl(stageDir, errOut, winErrOut)) {
        fs::removeAll(stageDir);
        return false;
    }
    if (!TrTarExtractStrict(tarData.data(), actualSize, stageDir.c_str(), winErrOut)) {
        errOut = L"Could not unpack the installer files.";
        fs::removeAll(stageDir);
        return false;
    }
    stageDirOut = std::move(stageDir);
    return true;
}

} // namespace installer
