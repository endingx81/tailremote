// Fork module (see FORK.md): manual Wake-on-LAN target entries window.
// Standard Win32 controls, independent of the panel's custom drawing.
// Entries live on this PC only (%LOCALAPPDATA%\TailRemote\wol-targets.json);
// waking sends the magic packet directly from this PC.
#include "fork/WolTargetsPanel.h"
#include "fork/WolTargets.h"

#include <string>
#include <thread>
#include <vector>

namespace tv::fork {
namespace {

constexpr wchar_t kClassName[] = L"TailRemoteWolTargetsFork";
HWND gWindow = nullptr;
HWND gList = nullptr, gName = nullptr, gAddress = nullptr, gPort = nullptr, gMac = nullptr;
HWND gWake = nullptr, gSave = nullptr, gDelete = nullptr, gNew = nullptr, gStatus = nullptr;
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
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (gWindow == hwnd) {
            gWindow = nullptr;
            gList = gName = gAddress = gPort = gMac = nullptr;
            gWake = gSave = gDelete = gNew = gStatus = nullptr;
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
    int w = px(460), h = px(470);
    int x = owner ? ownerRect.left + (ownerRect.right - ownerRect.left - w) / 2 : CW_USEDEFAULT;
    int y = owner ? ownerRect.top + px(40) : CW_USEDEFAULT;
    gWindow = CreateWindowExW(WS_EX_DLGMODALFRAME, kClassName,
                              tr(L"Wake-on-LAN targets", L"WoL 깨우기 항목"),
                              WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, w, h, owner, nullptr,
                              GetModuleHandleW(nullptr), nullptr);
    if (!gWindow) return;

    HFONT font = HFONT(GetStockObject(DEFAULT_GUI_FONT));
    auto label = [&](const wchar_t *text, int ly) {
        HWND c = makeControl(gWindow, L"STATIC", text, 0, px(16), px(ly), px(90), px(20), -1);
        SendMessageW(c, WM_SETFONT, WPARAM(font), TRUE);
    };
    auto edit = [&](int ly, int width, int id) {
        HWND c = makeControl(gWindow, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, px(110), px(ly), px(width),
                             px(24), id);
        SendMessageW(c, WM_SETFONT, WPARAM(font), TRUE);
        return c;
    };
    auto button = [&](const wchar_t *text, int bx, int by, int width, int id, bool def = false) {
        HWND c = makeControl(gWindow, L"BUTTON", text, def ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON, px(bx), px(by),
                             px(width), px(28), id);
        SendMessageW(c, WM_SETFONT, WPARAM(font), TRUE);
        return c;
    };

    gList = makeControl(gWindow, L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY, px(16), px(16), px(412),
                        px(150), IdList);
    SendMessageW(gList, WM_SETFONT, WPARAM(font), TRUE);
    label(tr(L"Name", L"이름"), 182);
    gName = edit(178, 318, IdName);
    label(tr(L"Address", L"주소"), 214);
    gAddress = edit(210, 318, IdAddress);
    label(tr(L"Port", L"포트"), 246);
    gPort = edit(242, 80, IdPort);
    label(tr(L"MAC", L"MAC 주소"), 278);
    gMac = edit(274, 200, IdMac);
    gWake = button(tr(L"Wake", L"깨우기"), 16, 316, 96, IdWake, true);
    gSave = button(tr(L"Add", L"추가"), 120, 316, 96, IdSave);
    gDelete = button(tr(L"Delete", L"삭제"), 224, 316, 96, IdDelete);
    gNew = button(tr(L"New", L"새 항목"), 328, 316, 100, IdNew);
    button(tr(L"Close", L"닫기"), 328, 356, 100, IdClose);
    gStatus = makeControl(gWindow, L"STATIC",
                          tr(L"Entries are stored on this PC only.",
                             L"항목은 이 PC에만 저장됩니다."),
                          SS_LEFT, px(16), px(360), px(300), px(40), IdStatus);
    SendMessageW(gStatus, WM_SETFONT, WPARAM(font), TRUE);

    gTargets = loadClientWolTargets();
    refreshList(-1);
    fillForm(-1);
    ShowWindow(gWindow, SW_SHOW);
    SetForegroundWindow(gWindow);
}

bool handleWolTargetsMessage(MSG &msg) {
    if (!gWindow || !IsWindow(gWindow)) return false;
    if (msg.hwnd != gWindow && !IsChild(gWindow, msg.hwnd)) return false;
    if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
        DestroyWindow(gWindow);
        return true;
    }
    return IsDialogMessageW(gWindow, &msg) != FALSE;
}

} // namespace tv::fork
