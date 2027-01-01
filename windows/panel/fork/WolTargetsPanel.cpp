// Fork module (see FORK.md): manual Wake-on-LAN target entries window.
// Standard Win32 controls, independent of the panel's custom drawing.
// Entries live on this PC only (%LOCALAPPDATA%\TailRemote\wol-targets.json);
// waking sends the magic packet directly from this PC.
#include "fork/WolTargetsPanel.h"
#include "fork/WolSetup.h"
#include "fork/WolTargets.h"
#include "WakeOnLAN.h"

#include <string>
#include <thread>
#include <vector>

namespace tv::fork {
namespace {

constexpr wchar_t kClassName[] = L"TailRemoteWolTargetsFork";
HWND gWindow = nullptr;
HWND gList = nullptr, gName = nullptr, gAddress = nullptr, gPort = nullptr, gMac = nullptr;
HWND gWake = nullptr, gSave = nullptr, gDelete = nullptr, gNew = nullptr, gStatus = nullptr;
HWND gAdapter = nullptr, gSetupStatus = nullptr;
HWND gSetupOn = nullptr, gSetupOff = nullptr, gSetupRefresh = nullptr, gHelp = nullptr;
HWND gHelpWindow = nullptr;
WolSetupStatus gSetup;
bool gKorean = false;
std::vector<WolTarget> gTargets;
int gEditing = -1; // index being edited, -1 = new entry

enum ControlId {
    IdList = 101,
    IdName,
    IdAddress,
    IdPort,
    IdMac,
    IdWake,
    IdSave,
    IdDelete,
    IdNew,
    IdClose,
    IdStatus,
    IdAdapter,
    IdSetupOn,
    IdSetupOff,
    IdSetupRefresh,
    IdHelp,
    IdHelpClose,
};

const wchar_t *tr(const wchar_t *english, const wchar_t *korean) { return gKorean ? korean : english; }

std::wstring wide(const std::string &s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}
std::string utf8(const std::wstring &w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring editText(HWND edit) {
    int n = GetWindowTextLengthW(edit);
    std::wstring w(size_t(n) + 1, L'\0');
    GetWindowTextW(edit, w.data(), n + 1);
    w.resize(size_t(n));
    return w;
}
void setStatus(const std::wstring &text) { SetWindowTextW(gStatus, text.c_str()); }

// A single-line EDIT taller than its font draws text against the top
// edge (there is no ES_VCENTER). Shrink the formatting rectangle so the
// one line sits vertically centered in the box. Call after WM_SETFONT.
void centerSingleLineEdit(HWND edit) {
    RECT rc{};
    GetClientRect(edit, &rc);
    HDC dc = GetDC(edit);
    if (!dc) return;
    HFONT font = HFONT(SendMessageW(edit, WM_GETFONT, 0, 0));
    HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    if (old) SelectObject(dc, old);
    ReleaseDC(edit, dc);
    const int lineHeight = int(tm.tmHeight) + int(tm.tmExternalLeading);
    const int top = (int(rc.bottom - rc.top) - lineHeight) / 2;
    if (top <= 0) return;
    RECT fmt = rc;
    fmt.top += top;
    fmt.left += 2;
    fmt.right -= 2;
    SendMessageW(edit, EM_SETRECT, 0, LPARAM(&fmt));
}

// Small inset so read-only multi-line text does not hug the border.
void padMultiLineEdit(HWND edit) {
    SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(6, 6));
    RECT rc{};
    GetClientRect(edit, &rc);
    rc.top += 4;
    rc.left += 2;
    rc.right -= 2;
    rc.bottom -= 2;
    SendMessageW(edit, EM_SETRECT, 0, LPARAM(&rc));
}

void refreshList(int select = -1) {
    SendMessageW(gList, LB_RESETCONTENT, 0, 0);
    for (const auto &t : gTargets) {
        std::wstring line = wide(t.name) + L"  (" + wide(t.address) + L":" +
                            std::to_wstring(t.port) + L", " + wide(t.mac) + L")";
        SendMessageW(gList, LB_ADDSTRING, 0, LPARAM(line.c_str()));
    }
    if (select >= 0 && select < int(gTargets.size()))
        SendMessageW(gList, LB_SETCURSEL, WPARAM(select), 0);
    EnableWindow(gWake, select >= 0);
    EnableWindow(gDelete, select >= 0);
}

void fillForm(int index) {
    gEditing = index;
    if (index >= 0 && index < int(gTargets.size())) {
        const auto &t = gTargets[size_t(index)];
        SetWindowTextW(gName, wide(t.name).c_str());
        SetWindowTextW(gAddress, wide(t.address).c_str());
        SetWindowTextW(gPort, std::to_wstring(t.port).c_str());
        SetWindowTextW(gMac, wide(t.mac).c_str());
    } else {
        SetWindowTextW(gName, L"");
        SetWindowTextW(gAddress, L"");
        SetWindowTextW(gPort, L"9");
        SetWindowTextW(gMac, L"");
    }
    SetWindowTextW(gSave, gEditing >= 0 ? tr(L"Save", L"저장") : tr(L"Add", L"추가"));
}

bool persist() {
    std::string err;
    if (!saveClientWolTargets(gTargets, &err)) {
        setStatus(wide(err));
        return false;
    }
    return true;
}

void onSave() {
    WolTarget t;
    t.name = utf8(editText(gName));
    t.address = utf8(editText(gAddress));
    t.mac = utf8(editText(gMac));
    std::wstring portText = editText(gPort);
    long port = portText.empty() ? 9 : wcstol(portText.c_str(), nullptr, 10);
    if (port < 1 || port > 65535) {
        setStatus(tr(L"Port must be between 1 and 65535.", L"포트는 1~65535 사이여야 합니다."));
        return;
    }
    t.port = uint16_t(port);
    if (auto err = validateWolTarget(t, true)) {
        setStatus(wide(*err));
        return;
    }
    // Store/show the canonical form whatever format was typed
    // (hyphen ipconfig style, plain digits, Cisco dots, ...).
    if (auto mac = wol::normalizeMac(t.mac)) t.mac = *mac;
    int index = gEditing;
    if (index >= 0 && index < int(gTargets.size()))
        gTargets[size_t(index)] = t;
    else {
        gTargets.push_back(t);
        index = int(gTargets.size()) - 1;
    }
    if (!persist()) return;
    refreshList(index);
    fillForm(index);
    setStatus(tr(L"Saved on this PC.", L"이 PC에 저장했습니다."));
}

void onDelete() {
    int index = int(SendMessageW(gList, LB_GETCURSEL, 0, 0));
    if (index < 0 || index >= int(gTargets.size())) return;
    gTargets.erase(gTargets.begin() + index);
    if (!persist()) return;
    refreshList(-1);
    fillForm(-1);
    setStatus(tr(L"Deleted.", L"삭제했습니다."));
}

void onWake() {
    int index = int(SendMessageW(gList, LB_GETCURSEL, 0, 0));
    if (index < 0 || index >= int(gTargets.size())) return;
    const WolTarget t = gTargets[size_t(index)];
    EnableWindow(gWake, FALSE);
    setStatus(tr(L"Sending wake packet...", L"깨우기 신호를 보내는 중..."));
    std::thread([t] {
        std::string err, resolved;
        int status = 0;
        bool ok = sendWolTarget(t.address, t.port, t.mac, &err, &status, &resolved);
        std::wstring text = ok ? wide(t.name) + tr(L": wake packet sent to ", L": 깨우기 신호 전송 (") +
                                     wide(resolved) + L":" + std::to_wstring(t.port) +
                                     (gKorean ? L")" : L"")
                               : wide(err);
        // Post back through a heap string; the window may be gone by then.
        auto *payload = new std::wstring(std::move(text));
        if (!gWindow || !PostMessageW(gWindow, WM_APP + 1, 0, LPARAM(payload)))
            delete payload;
    }).detach();
}


std::wstring onOff(int value) {
    if (value > 0) return tr(L"on", L"켜짐");
    if (value == 0) return tr(L"off", L"꺼짐");
    return tr(L"unknown", L"알 수 없음");
}

void showSetupStatus(int index);

void refreshSetup() {
    gSetup = queryWolSetupStatus();
    SendMessageW(gAdapter, CB_RESETCONTENT, 0, 0);
    for (const auto &a : gSetup.adapters) {
        std::wstring line = a.friendlyName + L" - " + a.description + L" (" + a.mac + L")" +
                            (a.up ? L"" : tr(L" [disconnected]", L" [연결 안 됨]"));
        SendMessageW(gAdapter, CB_ADDSTRING, 0, LPARAM(line.c_str()));
    }
    if (!gSetup.adapters.empty()) SendMessageW(gAdapter, CB_SETCURSEL, 0, 0);
    bool any = !gSetup.adapters.empty();
    EnableWindow(gSetupOn, any);
    EnableWindow(gSetupOff, any);
    showSetupStatus(any ? 0 : -1);
}

void showSetupStatus(int index) {
    bool any = index >= 0 && index < int(gSetup.adapters.size());
    std::wstring text;
    if (!gSetup.error.empty()) {
        text = tr(L"Could not read adapters: ", L"어댑터를 읽지 못했습니다: ") + gSetup.error;
    } else if (!any) {
        text = tr(L"No wired network adapter found. Wake-on-LAN usually needs a wired adapter.",
                  L"유선 네트워크 어댑터가 없습니다. WoL은 보통 유선 어댑터가 필요합니다.");
    } else {
        const auto &a = gSetup.adapters[size_t(index)];
        text += tr(L"Magic packet wake (WakeOnMagicPacket): ", L"매직 패킷 깨우기(WakeOnMagicPacket): ") +
                onOff(a.magicPacket);
        if (a.magicPacket < 0 && !a.note.empty()) text += L" (" + a.note + L")";
        text += L"\r\n";
        text += tr(L"Device can wake the computer: ", L"장치가 컴퓨터를 깨울 수 있음: ");
        text += a.wakeArmedKnown ? onOff(a.wakeArmed ? 1 : 0) : onOff(-1);
        text += L"\r\n";
        text += tr(L"Fast Startup: ", L"빠른 시작: ") + onOff(gSetup.fastStartup) +
                tr(L" (must be off for reliable wake)", L" (깨우려면 꺼져 있어야 합니다)");
        text += L"\r\n";
        text += tr(L"BIOS/UEFI Wake-on-LAN cannot be changed here; see Help.",
                   L"BIOS/UEFI WoL은 여기서 바꿀 수 없습니다. 도움말을 보세요.");
    }
    SetWindowTextW(gSetupStatus, text.c_str());
}

void onSetupApply(bool enable) {
    int index = int(SendMessageW(gAdapter, CB_GETCURSEL, 0, 0));
    if (index < 0 || index >= int(gSetup.adapters.size())) return;
    const WolAdapterInfo adapter = gSetup.adapters[size_t(index)];
    EnableWindow(gSetupOn, FALSE);
    EnableWindow(gSetupOff, FALSE);
    setStatus(enable ? tr(L"Turning WoL settings on (administrator approval may appear)...",
                          L"WoL 설정을 켜는 중입니다(관리자 승인 창이 뜰 수 있습니다)...")
                     : tr(L"Turning WoL settings off (administrator approval may appear)...",
                          L"WoL 설정을 끄는 중입니다(관리자 승인 창이 뜰 수 있습니다)..."));
    HWND owner = gWindow;
    std::thread([adapter, enable, owner] {
        WolSetupResult r = applyWolSetup(adapter, enable, owner);
        std::wstring text;
        if (!r.error.empty()) {
            text = tr(L"WoL setup failed: ", L"WoL 설정 실패: ") + r.error;
        } else {
            auto stepName = [](const std::wstring &key) {
                if (key == L"magic")
                    return tr(L"Magic packet wake", L"매직 패킷 깨우기");
                if (key == L"armed")
                    return tr(L"Device wake arming", L"장치 깨우기 허용");
                return tr(L"Fast Startup", L"빠른 시작");
            };
            for (const auto &line : r.lines) {
                size_t p1 = line.find(L'|');
                size_t p2 = p1 == std::wstring::npos ? p1 : line.find(L'|', p1 + 1);
                std::wstring kind = line.substr(0, p1);
                std::wstring key = p1 == std::wstring::npos
                                       ? L""
                                       : line.substr(p1 + 1, (p2 == std::wstring::npos
                                                                  ? line.size()
                                                                  : p2) - p1 - 1);
                if (!text.empty()) text += L" / ";
                text += std::wstring(stepName(key)) + (kind == L"OK" ? tr(L": done", L": 완료")
                                                       : tr(L": failed", L": 실패"));
                if (kind != L"OK" && p2 != std::wstring::npos)
                    text += L" (" + line.substr(p2 + 1) + L")";
            }
            text += tr(L". BIOS/UEFI WoL must also be on (see Help).",
                       L". BIOS/UEFI WoL도 켜져 있어야 합니다(도움말 참고).");
        }
        auto *payload = new std::wstring(std::move(text));
        if (!gWindow || !PostMessageW(gWindow, WM_APP + 2, 0, LPARAM(payload)))
            delete payload;
    }).detach();
}

const wchar_t *helpText() {
    if (gKorean) {
        return L"Wake-on-LAN 도움말\r\n"
               L"\r\n"
               L"1) BIOS/UEFI에서 WoL 켜기\r\n"
               L"PC를 재시작해 BIOS/UEFI 설정에 들어가 Wake on LAN / Power On By PCI-E / "
               L"Resume by LAN 같은 항목을 켜세요. 이름은 제조사마다 다릅니다. 이 설정은 "
               L"Windows 프로그램으로 바꿀 수 없습니다.\r\n"
               L"\r\n"
               L"2) Windows 설정 켜기\r\n"
               L"이 창의 'WoL 설정 켜기' 버튼을 누르면 선택한 유선 어댑터의 매직 패킷 "
               L"깨우기, 장치 깨우기 허용, 빠른 시작 끄기를 한 번에 적용합니다. 관리자 "
               L"승인이 필요할 수 있습니다. 현재 상태는 버튼 위쪽에 표시됩니다.\r\n"
               L"\r\n"
               L"3) 깨우기 항목 입력\r\n"
               L"이름, 주소(호스트명/DDNS/IP), 포트(기본 9), MAC 주소를 입력해 항목을 "
               L"추가하세요. 항목은 이 클라이언트에만 저장됩니다. MAC 주소는 깨울 PC에서 "
               L"명령 프롬프트에 ipconfig /all 을 입력하면 '물리적 주소'로 확인할 수 "
               L"있습니다. 하이픈 형식(34-5A-60-05-92-C4) 그대로 붙여넣어도 되고, "
               L"콜론·구분자 없는 12자리·점 형식도 됩니다.\r\n"
               L"\r\n"
               L"4) 외부에서 깨우기 (공유기 포트포워딩)\r\n"
               L"집 밖에서 깨우려면 공유기에 UDP 포트포워딩 규칙이 필요합니다. 외부 포트는 "
               L"항목에 입력한 포트와 같게, 내부 IP는 깨울 PC 주소(또는 브로드캐스트 "
               L"192.168.0.255), 내부 포트는 9로 설정하세요. 항목 주소에는 공유기 외부 "
               L"IP나 DDNS 주소를 넣습니다.\r\n"
               L"\r\n"
               L"5) 같은 LAN의 켜진 tailremote로 깨우기\r\n"
               L"같은 네트워크에 켜져 있는 tailremote 기기가 있으면, 그 기기의 피어 목록에서 "
               L"오프라인 PC를 깨울 수 있습니다. 이 경우 포트포워딩이 필요 없습니다.\r\n"
               L"\r\n"
               L"6) 안 깨질 때 점검\r\n"
               L"- BIOS/UEFI WoL이 켜져 있는지\r\n"
               L"- 빠른 시작이 꺼져 있는지 (켜져 있으면 종료 후 깨우기가 안 될 수 있음)\r\n"
               L"- 유선 케이블이 연결돼 있고 어댑터 표시등이 켜져 있는지\r\n"
               L"- 공유기가 브로드캐스트 전달을 막는지, PC가 꺼진 뒤 ARP 정보가 만료돼 "
               L"신호가 닿지 않는지\r\n"
               L"- 이중 NAT나 CGNAT 환경에서는 외부 포트포워딩이 동작하지 않을 수 있음\r\n"
               L"- 절전(S3)에서는 깨워지지만 완전 종료(S5)에서는 BIOS 설정에 따라 다름";
    }
    return L"Wake-on-LAN help\r\n"
           L"\r\n"
           L"1) Turn on WoL in BIOS/UEFI\r\n"
           L"Restart the PC, enter BIOS/UEFI setup, and enable Wake on LAN / Power On "
           L"By PCI-E / Resume by LAN (name varies by vendor). This cannot be changed "
           L"from Windows.\r\n"
           L"\r\n"
           L"2) Turn on Windows settings\r\n"
           L"The 'Turn WoL on' button in this window applies magic-packet wake, device "
           L"wake arming, and Fast Startup off for the selected wired adapter. "
           L"Administrator approval may be required. Current state is shown above the "
           L"buttons.\r\n"
           L"\r\n"
           L"3) Add a wake entry\r\n"
           L"Enter a name, address (hostname/DDNS/IP), port (default 9), and MAC "
           L"address. Entries are stored on this client only. Find the MAC on the "
           L"target PC with ipconfig /all ('Physical Address'); the hyphen form "
           L"(34-5A-60-05-92-C4) can be pasted as-is, and colon, plain 12-digit, "
           L"and dot forms are accepted too.\r\n"
           L"\r\n"
           L"4) Wake from outside (router port forwarding)\r\n"
           L"Add a UDP port-forwarding rule on the router: external port = the port in "
           L"your entry, internal IP = the sleeping PC (or broadcast 192.168.0.255), "
           L"internal port 9. Use the router's external IP or DDNS name as the entry "
           L"address.\r\n"
           L"\r\n"
           L"5) Wake via an awake tailremote peer\r\n"
           L"If another tailremote device is awake on the same LAN, wake the offline PC "
           L"from its peer list. No port forwarding is needed then.\r\n"
           L"\r\n"
           L"6) If it does not wake\r\n"
           L"- BIOS/UEFI WoL enabled?\r\n"
           L"- Fast Startup off? (it can block wake after shutdown)\r\n"
           L"- Wired cable connected and adapter LED on?\r\n"
           L"- Router blocking broadcast, or ARP entry expired while the PC was off?\r\n"
           L"- Double NAT / CGNAT can make external port forwarding impossible\r\n"
           L"- Sleep (S3) usually wakes; full shutdown (S5) depends on BIOS settings";
}

LRESULT CALLBACK helpProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_COMMAND && (LOWORD(wParam) == IdHelpClose || LOWORD(wParam) == IDCANCEL)) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY) {
        if (gHelpWindow == hwnd) gHelpWindow = nullptr;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void openHelp(HWND owner) {
    if (gHelpWindow && IsWindow(gHelpWindow)) {
        SetForegroundWindow(gHelpWindow);
        return;
    }
    WNDCLASSW wc{};
    wc.lpfnWndProc = helpProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"TailRemoteWolHelpFork";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = HBRUSH(COLOR_BTNFACE + 1);
    RegisterClassW(&wc);
    UINT dpi = owner ? GetDpiForWindow(owner) : GetDpiForSystem();
    auto px = [dpi](int v) { return MulDiv(v, int(dpi), 96); };
    RECT r{};
    if (owner) GetWindowRect(owner, &r);
    int w = px(520), h = px(560);
    int x = owner ? r.left + (r.right - r.left - w) / 2 : CW_USEDEFAULT;
    int y = owner ? r.top + px(20) : CW_USEDEFAULT;
    gHelpWindow = CreateWindowExW(WS_EX_DLGMODALFRAME, L"TailRemoteWolHelpFork",
                                  tr(L"Wake-on-LAN help", L"WoL 도움말"),
                                  WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, w, h, owner, nullptr,
                                  GetModuleHandleW(nullptr), nullptr);
    if (!gHelpWindow) return;
    HFONT font = HFONT(GetStockObject(DEFAULT_GUI_FONT));
    HWND text = CreateWindowExW(0, L"EDIT", helpText(),
                                WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | ES_MULTILINE |
                                    ES_READONLY | ES_AUTOVSCROLL,
                                px(16), px(16), px(472), px(456), gHelpWindow,
                                HMENU(INT_PTR(-1)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(text, WM_SETFONT, WPARAM(font), TRUE);
    padMultiLineEdit(text);
    HWND close = CreateWindowExW(0, L"BUTTON", tr(L"Close", L"닫기"),
                                 WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, px(388), px(484),
                                 px(100), px(28), gHelpWindow, HMENU(INT_PTR(IdHelpClose)),
                                 GetModuleHandleW(nullptr), nullptr);
    SendMessageW(close, WM_SETFONT, WPARAM(font), TRUE);
    ShowWindow(gHelpWindow, SW_SHOW);
    SetForegroundWindow(gHelpWindow);
}

LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        int code = HIWORD(wParam);
        if (id == IdList && code == LBN_SELCHANGE) {
            int index = int(SendMessageW(gList, LB_GETCURSEL, 0, 0));
            fillForm(index);
            EnableWindow(gWake, index >= 0);
            EnableWindow(gDelete, index >= 0);
        } else if (id == IdList && code == LBN_DBLCLK) {
            onWake();
        } else if (id == IdSave) {
            onSave();
        } else if (id == IdDelete) {
            onDelete();
        } else if (id == IdNew) {
            SendMessageW(gList, LB_SETCURSEL, WPARAM(-1), 0);
            fillForm(-1);
            EnableWindow(gWake, FALSE);
            EnableWindow(gDelete, FALSE);
            SetFocus(gName);
        } else if (id == IdWake) {
            onWake();
        } else if (id == IdAdapter && code == CBN_SELCHANGE) {
            showSetupStatus(int(SendMessageW(gAdapter, CB_GETCURSEL, 0, 0)));
        } else if (id == IdSetupOn) {
            onSetupApply(true);
        } else if (id == IdSetupOff) {
            onSetupApply(false);
        } else if (id == IdSetupRefresh) {
            refreshSetup();
            setStatus(tr(L"WoL status refreshed.", L"WoL 상태를 새로고침했습니다."));
        } else if (id == IdHelp) {
            openHelp(hwnd);
        } else if (id == IdClose || id == IDCANCEL) {
            DestroyWindow(hwnd);
        }
        return 0;
    }
    case WM_APP + 1: {
        auto *payload = reinterpret_cast<std::wstring *>(lParam);
        if (payload) {
            setStatus(*payload);
            delete payload;
        }
        EnableWindow(gWake, SendMessageW(gList, LB_GETCURSEL, 0, 0) >= 0);
        return 0;
    }
    case WM_APP + 2: {
        auto *payload = reinterpret_cast<std::wstring *>(lParam);
        if (payload) {
            setStatus(*payload);
            delete payload;
        }
        refreshSetup(); // re-read actual state after applying
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (gWindow == hwnd) {
            gWindow = nullptr;
            gList = gName = gAddress = gPort = gMac = nullptr;
            gWake = gSave = gDelete = gNew = gStatus = nullptr;
            gAdapter = gSetupStatus = nullptr;
            gSetupOn = gSetupOff = gSetupRefresh = gHelp = nullptr;
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

HWND makeControl(HWND parent, const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w,
                 int h, int id) {
    return CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, parent,
                           HMENU(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
}

} // namespace

void openWolTargetsPanel(HWND owner, bool korean) {
    gKorean = korean;
    if (gWindow && IsWindow(gWindow)) {
        SetForegroundWindow(gWindow);
        return;
    }
    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClassName;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = HBRUSH(COLOR_BTNFACE + 1);
    RegisterClassW(&wc); // harmless if already registered

    UINT dpi = owner ? GetDpiForWindow(owner) : GetDpiForSystem();
    auto px = [dpi](int v) { return MulDiv(v, int(dpi), 96); };
    RECT ownerRect{};
    if (owner) GetWindowRect(owner, &ownerRect);
    int w = px(500), h = px(640);
    int x = owner ? ownerRect.left + (ownerRect.right - ownerRect.left - w) / 2 : CW_USEDEFAULT;
    int y = owner ? ownerRect.top + px(40) : CW_USEDEFAULT;
    gWindow = CreateWindowExW(WS_EX_DLGMODALFRAME, kClassName,
                              tr(L"Wake-on-LAN targets", L"WoL 깨우기 항목"),
                              WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, w, h, owner, nullptr,
                              GetModuleHandleW(nullptr), nullptr);
    if (!gWindow) return;

    HFONT font = HFONT(GetStockObject(DEFAULT_GUI_FONT));
    auto label = [&](const wchar_t *text, int ly) {
        HWND c = makeControl(gWindow, L"STATIC", text, SS_LEFT | SS_CENTERIMAGE, px(16), px(ly),
                             px(90), px(24), -1);
        SendMessageW(c, WM_SETFONT, WPARAM(font), TRUE);
    };
    auto edit = [&](int ly, int width, int id) {
        HWND c = makeControl(gWindow, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, px(110), px(ly), px(width),
                             px(24), id);
        SendMessageW(c, WM_SETFONT, WPARAM(font), TRUE);
        centerSingleLineEdit(c);
        return c;
    };
    auto button = [&](const wchar_t *text, int bx, int by, int width, int id, bool def = false) {
        HWND c = makeControl(gWindow, L"BUTTON", text, def ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON, px(bx), px(by),
                             px(width), px(28), id);
        SendMessageW(c, WM_SETFONT, WPARAM(font), TRUE);
        return c;
    };

    gList = makeControl(gWindow, L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY, px(16), px(16), px(452),
                        px(110), IdList);
    SendMessageW(gList, WM_SETFONT, WPARAM(font), TRUE);
    label(tr(L"Name", L"이름"), 138);
    gName = edit(138, 358, IdName);
    label(tr(L"Address", L"주소"), 170);
    gAddress = edit(170, 358, IdAddress);
    label(tr(L"Port", L"포트"), 202);
    gPort = edit(202, 80, IdPort);
    label(tr(L"MAC", L"MAC 주소"), 234);
    gMac = edit(234, 200, IdMac);
    gWake = button(tr(L"Wake", L"깨우기"), 16, 272, 104, IdWake, true);
    gSave = button(tr(L"Add", L"추가"), 128, 272, 104, IdSave);
    gDelete = button(tr(L"Delete", L"삭제"), 240, 272, 104, IdDelete);
    gNew = button(tr(L"New", L"새 항목"), 352, 272, 116, IdNew);
    button(tr(L"Close", L"닫기"), 368, 556, 100, IdClose);
    gStatus = makeControl(gWindow, L"STATIC",
                          tr(L"Entries are stored on this PC only.",
                             L"항목은 이 PC에만 저장됩니다."),
                          SS_LEFT, px(16), px(308), px(452), px(36), IdStatus);
    SendMessageW(gStatus, WM_SETFONT, WPARAM(font), TRUE);

    {
        HWND title = makeControl(gWindow, L"STATIC",
                                 tr(L"This PC's Wake-on-LAN settings", L"이 PC의 WoL 설정"),
                                 SS_LEFT | SS_CENTERIMAGE, px(16), px(348), px(300), px(24), -1);
        SendMessageW(title, WM_SETFONT, WPARAM(font), TRUE);
    }
    gAdapter = makeControl(gWindow, L"COMBOBOX", L"",
                           CBS_DROPDOWNLIST | WS_VSCROLL, px(16), px(374), px(452), px(200),
                           IdAdapter);
    SendMessageW(gAdapter, WM_SETFONT, WPARAM(font), TRUE);
    gSetupStatus = makeControl(gWindow, L"EDIT", L"",
                               WS_BORDER | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, px(16),
                               px(406), px(452), px(92), -1);
    SendMessageW(gSetupStatus, WM_SETFONT, WPARAM(font), TRUE);
    padMultiLineEdit(gSetupStatus);
    gSetupOn = button(tr(L"Turn WoL on", L"WoL 설정 켜기"), 16, 508, 132, IdSetupOn);
    gSetupOff = button(tr(L"Turn off", L"끄기"), 156, 508, 88, IdSetupOff);
    gSetupRefresh = button(tr(L"Refresh", L"새로고침"), 252, 508, 104, IdSetupRefresh);
    gHelp = button(tr(L"Help", L"도움말"), 364, 508, 104, IdHelp);

    gTargets = loadClientWolTargets();
    refreshList(-1);
    fillForm(-1);
    refreshSetup();
    ShowWindow(gWindow, SW_SHOW);
    SetForegroundWindow(gWindow);
}

bool handleWolTargetsMessage(MSG &msg) {
    if (gHelpWindow && IsWindow(gHelpWindow) &&
        (msg.hwnd == gHelpWindow || IsChild(gHelpWindow, msg.hwnd))) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            DestroyWindow(gHelpWindow);
            return true;
        }
        return IsDialogMessageW(gHelpWindow, &msg) != FALSE;
    }
    if (!gWindow || !IsWindow(gWindow)) return false;
    if (msg.hwnd != gWindow && !IsChild(gWindow, msg.hwnd)) return false;
    if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
        DestroyWindow(gWindow);
        return true;
    }
    return IsDialogMessageW(gWindow, &msg) != FALSE;
}

} // namespace tv::fork
