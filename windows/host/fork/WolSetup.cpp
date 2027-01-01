// Fork module (see FORK.md): Windows Wake-on-LAN setup status/apply.
#include "fork/WolSetup.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <fstream>
#include <sstream>

namespace tv::fork {
namespace {

std::wstring regString(HKEY key, const wchar_t *name) {
    wchar_t buf[512]{};
    DWORD type = 0, size = sizeof(buf) - sizeof(wchar_t);
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE *>(buf), &size) !=
            ERROR_SUCCESS ||
        type != REG_SZ)
        return {};
    return buf;
}

bool iequals(const std::wstring &a, const std::wstring &b) {
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
}

bool containsInsensitive(const std::wstring &haystack, const wchar_t *needle) {
    std::wstring h = haystack, n = needle;
    for (auto &c : h) c = towlower(c);
    for (auto &c : n) c = towlower(c);
    return h.find(n) != std::wstring::npos;
}

// Virtual adapters cannot wake the PC; keep the list to physical wired NICs.
bool isVirtualAdapter(const std::wstring &friendly, const std::wstring &description) {
    static const wchar_t *kVirtual[] = {L"vmware", L"virtual", L"bluetooth", L"hyper-v",
                                        L"tailscale", L"wireguard", L"tap-", L"loopback",
                                        L"vpn", L"personal area network"};
    for (const wchar_t *word : kVirtual)
        if (containsInsensitive(friendly, word) || containsInsensitive(description, word))
            return true;
    return false;
}

// WakeOnMagicPacket advanced property from the adapter driver class key.
int readMagicPacket(const std::wstring &adapterGuid, std::wstring *note,
                    bool *exposes = nullptr, std::wstring *provider = nullptr) {
    const wchar_t *classPath =
        L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e972-e325-11ce-bfc1-08002be10318}";
    HKEY cls = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, classPath, 0, KEY_READ, &cls) != ERROR_SUCCESS) {
        if (note) *note = L"driver class key unreadable";
        return -1;
    }
    int result = -1;
    for (DWORD i = 0;; ++i) {
        wchar_t sub[64]{};
        DWORD subLen = DWORD(std::size(sub));
        if (RegEnumKeyExW(cls, i, sub, &subLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
            break;
        HKEY key = nullptr;
        if (RegOpenKeyExW(cls, sub, 0, KEY_READ, &key) != ERROR_SUCCESS) continue;
        std::wstring guid = regString(key, L"NetCfgInstanceId");
        if (!guid.empty() && iequals(guid, adapterGuid)) {
            if (provider) *provider = regString(key, L"ProviderName");
            // The driver only honors the value when it registers the
            // keyword under Ndi\params; the Microsoft inbox driver for
            // some Realtek NICs does not, which is why the CIM property
            // query fails there instead of merely reading "off".
            HKEY params = nullptr;
            bool exposed = false;
            if (RegOpenKeyExW(key, L"Ndi\\params", 0, KEY_READ, &params) == ERROR_SUCCESS) {
                for (const wchar_t *kw : {L"*WakeOnMagicPacket", L"WakeOnMagicPacket",
                                          L"S5WakeOnLan"}) {
                    HKEY kwKey = nullptr;
                    if (RegOpenKeyExW(params, kw, 0, KEY_READ, &kwKey) == ERROR_SUCCESS) {
                        exposed = true;
                        RegCloseKey(kwKey);
                        break;
                    }
                }
                RegCloseKey(params);
            }
            if (exposes) *exposes = exposed;
            std::wstring v = regString(key, L"*WakeOnMagicPacket");
            if (v.empty()) v = regString(key, L"WakeOnMagicPacket");
            if (v == L"1") result = 1;
            else if (v == L"0") result = 0;
            else if (note)
                *note = exposed ? L"WakeOnMagicPacket value not set yet"
                                : L"driver does not expose WakeOnMagicPacket";
            RegCloseKey(key);
            break;
        }
        RegCloseKey(key);
    }
    RegCloseKey(cls);
    if (result < 0 && note && note->empty()) *note = L"adapter driver key not found";
    return result;
}

std::wstring runCapture(const std::wstring &commandLine) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE readPipe = nullptr, writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) return {};
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = commandLine;
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                             nullptr, nullptr, &si, &pi);
    CloseHandle(writePipe);
    if (!ok) {
        CloseHandle(readPipe);
        return {};
    }
    std::string bytes;
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(readPipe, buf, sizeof(buf), &n, nullptr) && n > 0) bytes.append(buf, n);
    CloseHandle(readPipe);
    WaitForSingleObject(pi.hProcess, 10000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (bytes.empty()) return {};
    // powercfg writes in the OEM code page on localized Windows.
    int len = MultiByteToWideChar(CP_OEMCP, 0, bytes.data(), int(bytes.size()), nullptr, 0);
    std::wstring wide(size_t(len), L'\0');
    MultiByteToWideChar(CP_OEMCP, 0, bytes.data(), int(bytes.size()), wide.data(), len);
    return wide;
}

int readFastStartup() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power", 0, KEY_READ,
                      &key) != ERROR_SUCCESS)
        return -1;
    DWORD value = 0, type = 0, size = sizeof(value);
    LONG rc = RegQueryValueExW(key, L"HiberbootEnabled", nullptr, &type,
                               reinterpret_cast<BYTE *>(&value), &size);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS || type != REG_DWORD) return -1;
    return value ? 1 : 0;
}

bool isElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = sizeof(elevation);
    bool ok = GetTokenInformation(token, TokenElevation, &elevation, size, &size) &&
              elevation.TokenIsElevated;
    CloseHandle(token);
    return ok;
}

std::wstring tempPath(const wchar_t *suffix) {
    wchar_t dir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, dir);
    wchar_t name[MAX_PATH]{};
    swprintf_s(name, L"tailremote-wol-%lu-%llu%s", GetCurrentProcessId(),
               static_cast<unsigned long long>(GetTickCount64()), suffix);
    return std::wstring(dir) + name;
}

std::wstring readUtf8File(const std::wstring &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    std::string bytes = ss.str();
    if (bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) bytes.erase(0, 3);
    if (bytes.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), int(bytes.size()), nullptr, 0);
    std::wstring wide(size_t(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), int(bytes.size()), wide.data(), len);
    return wide;
}

} // namespace

std::wstring psQuote(const std::wstring &value) {
    std::wstring out = L"'";
    for (wchar_t c : value) {
        if (c == L'\'') out += L"''";
        else out += c;
    }
    out += L"'";
    return out;
}

bool wakeArmedLists(const std::wstring &powercfgOutput, const std::wstring &deviceName) {
    if (deviceName.empty()) return false;
    std::wistringstream lines(powercfgOutput);
    std::wstring line;
    while (std::getline(lines, line)) {
        while (!line.empty() && (line.back() == L'\r' || line.back() == L' ' || line.back() == L'\t'))
            line.pop_back();
        size_t first = line.find_first_not_of(L" \t");
        if (first == std::wstring::npos) continue;
        if (iequals(line.substr(first), deviceName)) return true;
    }
    return false;
}

std::wstring buildWolSetupScript(const std::wstring &friendlyName,
                                 const std::wstring &description, bool enable,
                                 const std::wstring &resultPath,
                                 const std::wstring &adapterGuid) {
    const wchar_t *value = enable ? L"1" : L"0";
    const wchar_t *display = enable ? L"Enabled" : L"Disabled";
    const wchar_t *powercfg = enable ? L"/deviceenablewake" : L"/devicedisablewake";
    const wchar_t *hiberboot = enable ? L"0" : L"1";
    std::wstring s;
    s += L"$ErrorActionPreference = 'Continue'\n";
    s += L"$lines = @()\n";
    // 1. Adapter WakeOnMagicPacket advanced property.
    s += L"try {\n";
    s += L"  $done = $false\n";
    s += L"  foreach ($kw in @('*WakeOnMagicPacket', 'WakeOnMagicPacket')) {\n";
    s += L"    try { Set-NetAdapterAdvancedProperty -Name " + psQuote(friendlyName) +
         L" -RegistryKeyword $kw -RegistryValue " + psQuote(value) +
         L" -NoRestart -ErrorAction Stop; $done = $true; break } catch {}\n";
    s += L"  }\n";
    s += L"  if (-not $done) {\n";
    s += L"    try { Set-NetAdapterAdvancedProperty -Name " + psQuote(friendlyName) +
         L" -DisplayName 'Wake on Magic Packet' -DisplayValue " + psQuote(display) +
         L" -NoRestart -ErrorAction Stop; $done = $true } catch { $cimErr = $_.Exception.Message }\n";
    s += L"  }\n";
    s += L"  if ($done) { $lines += 'OK|magic' } else { throw $cimErr }\n";
    s += L"} catch {\n";
    // Fallback: write the driver class registry key directly. The CIM
    // property query fails outright when the driver does not register
    // the keyword (Microsoft inbox driver on some Realtek NICs). Only
    // keys the driver registers under Ndi\\params count as supported;
    // writing an unregistered key is reported as WARN because an inbox
    // driver may simply ignore it (official vendor driver needed).
    s += L"  $cimErr = $_.Exception.Message\n";
    s += L"  try {\n";
    s += L"    $classPath = 'HKLM:\\SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e972-e325-11ce-bfc1-08002be10318}'\n";
    s += L"    $inst = $null\n";
    s += L"    foreach ($sub in Get-ChildItem $classPath -ErrorAction Stop) {\n";
    s += L"      $p = Get-ItemProperty $sub.PSPath -ErrorAction SilentlyContinue\n";
    s += L"      if ($p.NetCfgInstanceId -eq " + psQuote(adapterGuid) + L") { $inst = $sub; break }\n";
    s += L"    }\n";
    s += L"    if (-not $inst) { throw 'adapter driver registry key not found' }\n";
    s += std::wstring(L"    $supported = @()\n");
    s += L"    foreach ($kw in @('*WakeOnMagicPacket', 'WakeOnMagicPacket', 'S5WakeOnLan', '*WakeOnPattern')) {\n";
    s += L"      if (Test-Path (Join-Path $inst.PSPath ('Ndi\\params\\' + $kw))) { $supported += $kw }\n";
    s += L"    }\n";
    s += L"    if ($supported.Count -gt 0) {\n";
    s += L"      foreach ($kw in $supported) { Set-ItemProperty -Path $inst.PSPath -Name $kw -Value " +
         psQuote(value) + L" -ErrorAction Stop }\n";
    s += L"      $lines += 'OK|magic|registry fallback: ' + ($supported -join ', ')\n";
    s += L"    } else {\n";
    s += L"      Set-ItemProperty -Path $inst.PSPath -Name '*WakeOnMagicPacket' -Value " +
         psQuote(value) + L" -ErrorAction Stop\n";
    s += L"      $lines += 'WARN|magic|driver-not-exposed: ' + $cimErr\n";
    s += L"    }\n";
    s += L"  } catch { $lines += 'FAIL|magic|' + $cimErr + ' / registry: ' + $_.Exception.Message }\n";
    s += L"}\n";
    // 2. Device wake arming.
    s += L"try {\n";
    s += std::wstring(L"  & powercfg.exe ") + powercfg + L" " + psQuote(description) + L"\n";
    s += L"  if ($LASTEXITCODE -ne 0) { throw \"powercfg exit $LASTEXITCODE\" }\n";
    s += L"  $lines += 'OK|armed'\n";
    s += L"} catch { $lines += 'FAIL|armed|' + $_.Exception.Message }\n";
    // 3. Fast Startup.
    s += L"try {\n";
    s += L"  Set-ItemProperty -Path 'HKLM:\\SYSTEM\\CurrentControlSet\\Control\\Session "
         L"Manager\\Power' -Name HiberbootEnabled -Value " +
         std::wstring(hiberboot) + L" -ErrorAction Stop\n";
    s += L"  $lines += 'OK|faststartup'\n";
    s += L"} catch { $lines += 'FAIL|faststartup|' + $_.Exception.Message }\n";
    s += L"$lines | Out-File -FilePath " + psQuote(resultPath) + L" -Encoding utf8\n";
    return s;
}

WolSetupStatus queryWolSetupStatus() {
    WolSetupStatus status;
    status.fastStartup = readFastStartup();

    ULONG size = 15000;
    std::vector<BYTE> buffer(size);
    ULONG rc = GetAdaptersAddresses(AF_INET,
                                    GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                        GAA_FLAG_SKIP_DNS_SERVER,
                                    nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()),
                                    &size);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(size);
        rc = GetAdaptersAddresses(AF_INET,
                                  GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                      GAA_FLAG_SKIP_DNS_SERVER,
                                  nullptr,
                                  reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()), &size);
    }
    if (rc != ERROR_SUCCESS) {
        status.error = L"GetAdaptersAddresses failed (" + std::to_wstring(rc) + L")";
        return status;
    }
    std::wstring armed = runCapture(L"powercfg.exe /devicequery wake_armed");
    for (auto *adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()); adapter;
         adapter = adapter->Next) {
        if (adapter->IfType != IF_TYPE_ETHERNET_CSMACD) continue;
        if (adapter->PhysicalAddressLength != 6) continue;
        WolAdapterInfo info;
        info.friendlyName = adapter->FriendlyName ? adapter->FriendlyName : L"";
        info.description = adapter->Description ? adapter->Description : L"";
        if (isVirtualAdapter(info.friendlyName, info.description)) continue;
        info.up = adapter->OperStatus == IfOperStatusUp;
        wchar_t mac[32]{};
        swprintf_s(mac, L"%02X:%02X:%02X:%02X:%02X:%02X", adapter->PhysicalAddress[0],
                   adapter->PhysicalAddress[1], adapter->PhysicalAddress[2],
                   adapter->PhysicalAddress[3], adapter->PhysicalAddress[4],
                   adapter->PhysicalAddress[5]);
        info.mac = mac;
        std::wstring guid;
        if (adapter->AdapterName) {
            int len = MultiByteToWideChar(CP_ACP, 0, adapter->AdapterName, -1, nullptr, 0);
            guid.assign(size_t(len > 0 ? len - 1 : 0), L'\0');
            if (len > 1)
                MultiByteToWideChar(CP_ACP, 0, adapter->AdapterName, -1, guid.data(), len);
        }
        info.guid = guid;
        info.magicPacket =
            readMagicPacket(guid, &info.note, &info.driverExposesMagic, &info.driverProvider);
        if (!armed.empty()) {
            info.wakeArmedKnown = true;
            info.wakeArmed = wakeArmedLists(armed, info.description) ||
                             wakeArmedLists(armed, info.friendlyName);
        }
        status.adapters.push_back(std::move(info));
    }
    std::stable_sort(status.adapters.begin(), status.adapters.end(),
                     [](const WolAdapterInfo &a, const WolAdapterInfo &b) { return a.up && !b.up; });
    return status;
}

WolSetupResult applyWolSetup(const WolAdapterInfo &adapter, bool enable, void *owner) {
    WolSetupResult result;
    std::wstring scriptPath = tempPath(L".ps1");
    std::wstring resultPath = tempPath(L".txt");
    {
        std::wstring script =
            buildWolSetupScript(adapter.friendlyName, adapter.description, enable, resultPath,
                                adapter.guid);
        int len = WideCharToMultiByte(CP_UTF8, 0, script.data(), int(script.size()), nullptr, 0,
                                      nullptr, nullptr);
        std::string bytes(size_t(len), '\0');
        WideCharToMultiByte(CP_UTF8, 0, script.data(), int(script.size()), bytes.data(), len,
                            nullptr, nullptr);
        std::ofstream out(scriptPath, std::ios::binary);
        out << "\xEF\xBB\xBF" << bytes; // BOM so PowerShell reads non-ASCII names right
        if (!out) {
            result.error = L"could not write helper script";
            return result;
        }
    }
    std::wstring args = L"-NoProfile -ExecutionPolicy Bypass -File \"" + scriptPath + L"\"";
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.hwnd = static_cast<HWND>(owner);
    sei.lpVerb = isElevated() ? L"open" : L"runas";
    sei.lpFile = L"powershell.exe";
    sei.lpParameters = args.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) {
        DWORD err = GetLastError();
        result.error = err == ERROR_CANCELLED
                           ? L"administrator approval was declined"
                           : L"could not start elevated helper (error " + std::to_wstring(err) + L")";
        DeleteFileW(scriptPath.c_str());
        return result;
    }
    WaitForSingleObject(sei.hProcess, 120000);
    CloseHandle(sei.hProcess);
    std::wstring text = readUtf8File(resultPath);
    DeleteFileW(scriptPath.c_str());
    DeleteFileW(resultPath.c_str());
    if (text.empty()) {
        result.error = L"elevated helper produced no result";
        return result;
    }
    bool allOk = true;
    std::wistringstream lines(text);
    std::wstring line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.empty()) continue;
        result.lines.push_back(line);
        if (line.rfind(L"FAIL|", 0) == 0 || line.rfind(L"WARN|", 0) == 0) allOk = false;
    }
    result.ok = allOk && !result.lines.empty();
    return result;
}

} // namespace tv::fork
