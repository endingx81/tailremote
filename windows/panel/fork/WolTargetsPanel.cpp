// Fork module (see FORK.md): manual Wake-on-LAN target entries window.
// Styled after the panel itself (PanelRender.cpp theme colors): themed
// background, white/dark cards with rounded corners, flat input fields
// whose rounded borders the parent paints, and owner-drawn rounded
// buttons (accent primary, soft secondary). The controls underneath are
// still standard Win32 controls with the same ids and behavior.
// Entries live on this PC only (%LOCALAPPDATA%\TailRemote\wol-targets.json);
// waking sends the magic packet directly from this PC.
#include "fork/WolTargetsPanel.h"
#include "fork/WolSetup.h"
#include "fork/WolTargets.h"
#include "WakeOnLAN.h"

#include <commctrl.h>
#include <dwmapi.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <objbase.h> // IUnknown for gdiplus.h under WIN32_LEAN_AND_MEAN
#include <gdiplus.h>

#include <algorithm>
#include <string>
#include <thread>
#include <vector>

namespace tv::fork {
namespace {

constexpr wchar_t kClassName[] = L"TailRemoteWolTargetsFork";
HWND gWindow = nullptr;
HWND gList = nullptr, gName = nullptr, gAddress = nullptr, gPort = nullptr, gMac = nullptr;
HWND gModeDirect = nullptr, gModeIptime = nullptr, gRouterPass = nullptr;
HWND gAddressLabel = nullptr, gPortLabel = nullptr, gPassLabel = nullptr;
bool gIptimeMode = false; // form mode: false = general WoL, true = ipTIME only
HWND gWake = nullptr, gSave = nullptr, gDelete = nullptr, gNew = nullptr, gStatus = nullptr;
HWND gAdapter = nullptr, gSetupStatus = nullptr;
HWND gSetupOn = nullptr, gSetupOff = nullptr, gSetupRefresh = nullptr, gHelp = nullptr;
HWND gHelpWindow = nullptr;
HWND gHelpText = nullptr;
HWND gHotButton = nullptr; // owner-drawn button under the mouse, if any
WolSetupStatus gSetup;
std::wstring gLastSetupResult; // full apply result, shown in the scrollable status box
bool gKorean = false;
HWND gOwner = nullptr; // panel window, notified on entry changes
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
    IdModeDirect,
    IdModeIptime,
    IdRouterPass,
};

const wchar_t *tr(const wchar_t *english, const wchar_t *korean) { return gKorean ? korean : english; }

// --- Panel-style theme (colors copied from PanelRender.cpp initThemeColors) ---
struct Theme {
    UINT dpi = 0;
    bool dark = false;
    bool highContrast = false;
    COLORREF bg = 0, card = 0, input = 0, ink = 0, muted = 0, line = 0;
    COLORREF accent = 0, accentHover = 0, accentPressed = 0, accentText = 0, tint = 0;
    COLORREF btnFill = 0, btnHover = 0, btnPressed = 0, shadow = 0;
    HBRUSH bgBrush = nullptr, cardBrush = nullptr, inputBrush = nullptr;
    HFONT font = nullptr;       // Segoe UI 13
    HFONT fontSemi = nullptr;   // Segoe UI 13 semibold (primary buttons)
    HFONT fontHeader = nullptr; // Segoe UI 14 semibold (section headers)
    HFONT fontSmall = nullptr;  // Segoe UI 12 (status / setup detail)
};
Theme gTheme;

// Field rectangles are the rounded borders the parent paints; the actual
// control sits inset by spx(2) inside its field rectangle, leaving a 2px
// ring the focus border fits in without being clipped by the control.
// All values are
// logical pixels at 96 DPI, scaled by computeLayout(). Client area is
// 488x640: card1 y16..328, card2 y340..568, footer status/close y580..624.
struct Layout {
    RECT card1{}, card2{}, list{}, name{}, address{}, port{}, mac{}, setup{}, routerPass{};
};
Layout gLayout;
struct HelpLayout {
    RECT card{}, text{};
};
HelpLayout gHelpLayout;

int spx(int v) { return MulDiv(v, int(gTheme.dpi ? gTheme.dpi : 96), 96); }

HFONT makeFont(int size, int weight) {
    return CreateFontW(-spx(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

// Called when the main window is (re)created, i.e. while no WoL window is
// using the brushes/fonts, so they can be rebuilt for the current theme/DPI.
// Fonts and brushes are cached for the process lifetime after that.
void ensureTheme(UINT dpi) {
    const bool dpiChanged = gTheme.dpi != dpi;
    gTheme.dpi = dpi;
    HIGHCONTRASTW hc{sizeof hc};
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0);
    gTheme.highContrast = (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    DWORD light = 1, size = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER,
                 L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    gTheme.dark = !light && !gTheme.highContrast;
    auto pick = [&](int role, COLORREF lightColor, COLORREF darkColor) {
        return gTheme.highContrast ? GetSysColor(role) : light ? lightColor : darkColor;
    };
    gTheme.bg = pick(COLOR_WINDOW, RGB(250, 250, 252), RGB(28, 28, 30));
    gTheme.card = pick(COLOR_WINDOW, RGB(255, 255, 255), RGB(38, 38, 41));
    gTheme.input = pick(COLOR_WINDOW, RGB(250, 250, 252), RGB(28, 28, 30));
    gTheme.ink = pick(COLOR_WINDOWTEXT, RGB(24, 27, 33), RGB(242, 242, 245));
    gTheme.muted = pick(COLOR_WINDOWTEXT, RGB(112, 118, 129), RGB(154, 154, 162));
    gTheme.line = pick(COLOR_WINDOWTEXT, RGB(232, 234, 238), RGB(56, 56, 60));
    gTheme.accent = pick(COLOR_HIGHLIGHT, RGB(52, 124, 243), RGB(66, 138, 255));
    gTheme.accentHover = pick(COLOR_HIGHLIGHT, RGB(44, 116, 236), RGB(88, 152, 255));
    gTheme.accentPressed = pick(COLOR_HIGHLIGHT, RGB(38, 104, 220), RGB(52, 122, 235));
    gTheme.accentText = pick(COLOR_HIGHLIGHTTEXT, RGB(255, 255, 255), RGB(255, 255, 255));
    gTheme.tint = pick(COLOR_WINDOW, RGB(236, 243, 255), RGB(38, 50, 70));
    gTheme.btnFill = pick(COLOR_BTNFACE, RGB(250, 250, 252), RGB(50, 50, 55));
    gTheme.btnHover = pick(COLOR_BTNFACE, RGB(245, 246, 249), RGB(60, 60, 65));
    gTheme.btnPressed = pick(COLOR_BTNFACE, RGB(236, 238, 242), RGB(66, 66, 72));
    gTheme.shadow = pick(COLOR_WINDOW, RGB(237, 239, 243), RGB(22, 22, 24));
    for (HBRUSH *brush : {&gTheme.bgBrush, &gTheme.cardBrush, &gTheme.inputBrush}) {
        if (*brush) DeleteObject(*brush);
    }
    gTheme.bgBrush = CreateSolidBrush(gTheme.bg);
    gTheme.cardBrush = CreateSolidBrush(gTheme.card);
    gTheme.inputBrush = CreateSolidBrush(gTheme.input);
    if (dpiChanged || !gTheme.font) {
        for (HFONT *font : {&gTheme.font, &gTheme.fontSemi, &gTheme.fontHeader, &gTheme.fontSmall}) {
            if (*font) DeleteObject(*font);
        }
        gTheme.font = makeFont(13, FW_NORMAL);
        gTheme.fontSemi = makeFont(13, FW_SEMIBOLD);
        gTheme.fontHeader = makeFont(14, FW_SEMIBOLD);
        gTheme.fontSmall = makeFont(12, FW_NORMAL);
    }
}

Layout computeLayout(UINT dpi) {
    auto px = [dpi](int v) { return MulDiv(v, int(dpi), 96); };
    auto rect = [&](int x, int y, int w, int h) {
        return RECT{px(x), px(y), px(x + w), px(y + h)};
    };
    Layout l;
    l.card1 = rect(16, 16, 456, 380);   // y16..396
    l.list = rect(32, 54, 424, 104);    // header y28..48; inner 100 = 4 rows of 25
    l.name = rect(124, 168, 328, 30);   // labels x32 w84, fields x124
    // mode row y204 (general WoL / ipTIME only buttons)
    l.address = rect(124, 240, 328, 30);
    l.port = rect(124, 276, 120, 30);   // direct: ports; ipTIME: login ID
    l.mac = rect(312, 276, 140, 30);    // MAC label x252 w56
    l.routerPass = rect(124, 312, 328, 30); // ipTIME only
    l.card2 = rect(16, 408, 456, 228);  // y408..636, header y420..440,
    l.setup = rect(32, 488, 424, 88);   // combo y450..480 above it
    return l;                           // buttons y348 / y586, footer y648
}

HelpLayout computeHelpLayout(UINT dpi) {
    auto px = [dpi](int v) { return MulDiv(v, int(dpi), 96); };
    auto rect = [&](int x, int y, int w, int h) {
        return RECT{px(x), px(y), px(x + w), px(y + h)};
    };
    HelpLayout l;
    l.card = rect(16, 16, 456, 472); // client 488x554, close y504..538
    l.text = rect(32, 32, 424, 440);
    return l;
}

// Dark title bar + rounded corners + caption color, same DWM attributes
// the panel sets on its own window (20/33/35 in PanelRender.cpp).
void applyTitleBarTheme(HWND hwnd) {
    BOOL dark = gTheme.dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof dark);
    DWORD corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33, &corner, sizeof corner);
    COLORREF caption = gTheme.highContrast ? DWMWA_COLOR_DEFAULT : gTheme.bg;
    DwmSetWindowAttribute(hwnd, 35, &caption, sizeof caption);
}

// Scrollbars / combo face stay light in dark mode unless the control gets
// the dark Explorer theme. Loaded dynamically so no uxtheme.lib is needed;
// if it is unavailable the control simply keeps its default look.
void applyControlTheme(HWND control) {
    if (!control) return;
    using SetWindowThemeFn = HRESULT(WINAPI *)(HWND, LPCWSTR, LPCWSTR);
    static const SetWindowThemeFn setWindowTheme = [] {
        HMODULE module = LoadLibraryW(L"uxtheme.dll");
        return module ? reinterpret_cast<SetWindowThemeFn>(
                            GetProcAddress(module, "SetWindowTheme"))
                      : nullptr;
    }();
    if (setWindowTheme)
        setWindowTheme(control, gTheme.dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
}

void clampToWorkArea(HWND owner, int &x, int &y, int w, int h) {
    HMONITOR monitor = MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof info};
    if (!monitor || !GetMonitorInfoW(monitor, &info)) return;
    x = std::clamp(x, int(info.rcWork.left), std::max(int(info.rcWork.left), int(info.rcWork.right) - w));
    y = std::clamp(y, int(info.rcWork.top), std::max(int(info.rcWork.top), int(info.rcWork.bottom) - h));
}

// Corner radii: buttons and fields are nearly square (user request),
// cards keep the panel's rounder language.
int buttonRadius() { return std::max(2, spx(3)); }
int fieldRadius() { return std::max(2, spx(4)); }
int fieldInset() { return std::max(2, spx(2)); }

// Antialiased rounded rectangle via GDI+. Plain GDI RoundRect has no
// antialiasing, so the accent focus border's corners looked broken /
// stair-stepped when a field was selected. The border path is inset by
// half the pen width so the whole stroke stays inside rc (a centered
// stroke half outside the field was clipped by the child control and
// the card behind it, which also broke the corners).
void drawRounded(HDC dc, RECT rc, int radius, COLORREF fill, COLORREF border, int penWidth = 1) {
    static const ULONG_PTR gdiplusToken = [] {
        Gdiplus::GdiplusStartupInput input;
        ULONG_PTR token = 0;
        Gdiplus::GdiplusStartup(&token, &input, nullptr);
        return token;
    }();
    (void)gdiplusToken;
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    auto pathFor = [&](float inset, float r) {
        auto *path = new Gdiplus::GraphicsPath();
        const float x = float(rc.left) + inset, y = float(rc.top) + inset;
        const float w = float(rc.right - rc.left) - inset * 2;
        const float h = float(rc.bottom - rc.top) - inset * 2;
        const float d = std::max(0.0f, std::min(r, std::min(w, h) * 0.5f)) * 2;
        if (d <= 0.0f) {
            path->AddRectangle(Gdiplus::RectF(x, y, w, h));
            return path;
        }
        path->AddArc(x, y, d, d, 180, 90);
        path->AddArc(x + w - d, y, d, d, 270, 90);
        path->AddArc(x + w - d, y + h - d, d, d, 0, 90);
        path->AddArc(x, y + h - d, d, d, 90, 90);
        path->CloseFigure();
        return path;
    };
    {
        Gdiplus::GraphicsPath *fillPath = pathFor(0.0f, float(radius));
        Gdiplus::SolidBrush brush(Gdiplus::Color(255, GetRValue(fill), GetGValue(fill),
                                                 GetBValue(fill)));
        graphics.FillPath(&brush, fillPath);
        delete fillPath;
    }
    const float half = float(penWidth) * 0.5f;
    Gdiplus::GraphicsPath *borderPath =
        pathFor(half, std::max(0.0f, float(radius) - half));
    Gdiplus::Pen pen(Gdiplus::Color(255, GetRValue(border), GetGValue(border),
                                    GetBValue(border)),
                     float(penWidth));
    graphics.DrawPath(&pen, borderPath);
    delete borderPath;
}

void drawCard(HDC dc, RECT rc) {
    RECT shadow = rc;
    shadow.top += spx(2);
    shadow.bottom += spx(2);
    drawRounded(dc, shadow, spx(12), gTheme.shadow, gTheme.shadow);
    drawRounded(dc, rc, spx(12), gTheme.card, gTheme.line);
}

// Flat input field: the control inside has no border of its own, so the
// parent paints the rounded fill/border around it. The border turns
// accent while the control has keyboard focus.
void drawField(HDC dc, RECT rc, HWND control) {
    const bool focused = control && GetFocus() == control;
    drawRounded(dc, rc, fieldRadius(), gTheme.input, focused ? gTheme.accent : gTheme.line,
                focused ? std::max(2, spx(1)) : std::max(1, spx(1)));
}

// Clip a field control to the rounded shape its parent paints. Without
// this the control's square corners paint the input fill over the
// rounded border arc, so the field corners look cut off. The control
// sits inset by fieldInset(), so its radius is the field radius minus
// that. The 2px inset ring is where the parent paints the border, so
// the 2px focus border is never covered by the control itself.
void clipFieldCorners(HWND control, const RECT& field) {
    if (!control) return;
    const int inset = fieldInset();
    const int w = int(field.right - field.left) - inset * 2;
    const int h = int(field.bottom - field.top) - inset * 2;
    const int radius = std::max(1, fieldRadius() - inset);
    // CreateRoundRectRgn's right/bottom are exclusive; +1 keeps the
    // last row/column inside the region.
    HRGN region = CreateRoundRectRgn(0, 0, w + 1, h + 1, radius * 2, radius * 2);
    if (region && !SetWindowRgn(control, region, TRUE)) DeleteObject(region);
}

void paintMain(HWND hwnd) {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(hwnd, &ps);
    RECT client{};
    GetClientRect(hwnd, &client);
    FillRect(dc, &client, gTheme.bgBrush);
    drawCard(dc, gLayout.card1);
    drawCard(dc, gLayout.card2);
    drawField(dc, gLayout.list, gList);
    drawField(dc, gLayout.name, gName);
    drawField(dc, gLayout.address, gAddress);
    drawField(dc, gLayout.port, gPort);
    drawField(dc, gLayout.mac, gMac);
    if (gIptimeMode) drawField(dc, gLayout.routerPass, gRouterPass);
    drawField(dc, gLayout.setup, gSetupStatus);
    EndPaint(hwnd, &ps);
}

void paintHelp(HWND hwnd) {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(hwnd, &ps);
    RECT client{};
    GetClientRect(hwnd, &client);
    FillRect(dc, &client, gTheme.bgBrush);
    drawCard(dc, gHelpLayout.card);
    drawField(dc, gHelpLayout.text, gHelpText);
    EndPaint(hwnd, &ps);
}

// Shared WM_CTLCOLOR* handling: edits/listbox on the input fill, labels
// and headers on the card, the footer status on the window background.
// Read-only edits report through WM_CTLCOLORSTATIC, hence the check.
LRESULT ctlColor(UINT msg, WPARAM wParam, LPARAM lParam) {
    HDC dc = HDC(wParam);
    HWND control = HWND(lParam);
    SetBkMode(dc, OPAQUE);
    if (msg == WM_CTLCOLORSTATIC && control != gSetupStatus && control != gHelpText) {
        if (control == gStatus) {
            SetTextColor(dc, gTheme.muted);
            SetBkColor(dc, gTheme.bg);
            return LRESULT(gTheme.bgBrush);
        }
        SetTextColor(dc, gTheme.ink);
        SetBkColor(dc, gTheme.card);
        return LRESULT(gTheme.cardBrush);
    }
    SetTextColor(dc, gTheme.ink);
    SetBkColor(dc, gTheme.input);
    return LRESULT(gTheme.inputBrush);
}

std::wstring windowText(HWND control) {
    int n = GetWindowTextLengthW(control);
    std::wstring w(size_t(n) + 1, L'\0');
    GetWindowTextW(control, w.data(), n + 1);
    w.resize(size_t(n));
    return w;
}

// Owner-drawn rounded buttons (accent primary / soft secondary) and
// listbox rows (tint selection), matching the panel's button language.
bool drawItem(LPARAM lParam) {
    auto *di = reinterpret_cast<DRAWITEMSTRUCT *>(lParam);
    if (di->CtlType == ODT_BUTTON) {
        const bool primary = di->CtlID == IdWake || di->CtlID == IdSetupOn ||
                             (di->CtlID == IdModeDirect && !gIptimeMode) ||
                             (di->CtlID == IdModeIptime && gIptimeMode);
        const bool disabled = (di->itemState & ODS_DISABLED) != 0;
        const bool pressed = (di->itemState & ODS_SELECTED) != 0;
        const bool focused = (di->itemState & ODS_FOCUS) != 0;
        const bool hot = di->hwndItem == gHotButton;
        COLORREF fill, border, text;
        if (disabled) {
            fill = primary ? gTheme.tint : gTheme.bg;
            border = gTheme.line;
            text = gTheme.muted;
        } else if (primary) {
            fill = pressed ? gTheme.accentPressed : hot ? gTheme.accentHover : gTheme.accent;
            border = fill;
            text = gTheme.accentText;
        } else {
            fill = pressed ? gTheme.btnPressed : hot ? gTheme.btnHover : gTheme.btnFill;
            border = focused ? gTheme.accent : gTheme.line;
            text = gTheme.ink;
        }
        // Corners outside the rounded shape show what is behind the button:
        // the card for in-card buttons, the background for Close buttons.
        FillRect(di->hDC, &di->rcItem,
                 (di->CtlID == IdClose || di->CtlID == IdHelpClose) ? gTheme.bgBrush
                                                                     : gTheme.cardBrush);
        drawRounded(di->hDC, di->rcItem, buttonRadius(), fill, border,
                    focused && !primary ? std::max(2, spx(1)) : std::max(1, spx(1)));
        if (focused && primary && !disabled) {
            RECT ring = di->rcItem;
            InflateRect(&ring, -spx(3), -spx(3));
            drawRounded(di->hDC, ring, std::max(1, buttonRadius() - spx(3)), fill, text);
        }
        HFONT font = HFONT(SendMessageW(di->hwndItem, WM_GETFONT, 0, 0));
        HGDIOBJ oldFont = font ? SelectObject(di->hDC, font) : nullptr;
        SetBkMode(di->hDC, TRANSPARENT);
        SetTextColor(di->hDC, text);
        std::wstring label = windowText(di->hwndItem);
        DrawTextW(di->hDC, label.c_str(), -1, &di->rcItem,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (oldFont) SelectObject(di->hDC, oldFont);
        return true;
    }
    if (di->CtlType == ODT_LISTBOX) {
        FillRect(di->hDC, &di->rcItem, gTheme.inputBrush);
        if (di->itemID == UINT(-1)) return true;
        const bool selected = (di->itemState & ODS_SELECTED) != 0;
        if (selected) {
            HBRUSH tint = CreateSolidBrush(gTheme.tint);
            FillRect(di->hDC, &di->rcItem, tint);
            DeleteObject(tint);
        }
        int len = int(SendMessageW(di->hwndItem, LB_GETTEXTLEN, di->itemID, 0));
        if (len < 0) return true;
        std::wstring line(size_t(len) + 1, L'\0');
        SendMessageW(di->hwndItem, LB_GETTEXT, di->itemID, LPARAM(line.data()));
        line.resize(size_t(len));
        HFONT font = HFONT(SendMessageW(di->hwndItem, WM_GETFONT, 0, 0));
        HGDIOBJ oldFont = font ? SelectObject(di->hDC, font) : nullptr;
        SetBkMode(di->hDC, TRANSPARENT);
        SetTextColor(di->hDC, gTheme.ink);
        RECT textRect = di->rcItem;
        textRect.left += spx(10);
        textRect.right -= spx(10);
        DrawTextW(di->hDC, line.c_str(), -1, &textRect,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (oldFont) SelectObject(di->hDC, oldFont);
        if (di->itemState & ODS_FOCUS) {
            RECT focus = di->rcItem;
            InflateRect(&focus, -1, -1);
            DrawFocusRect(di->hDC, &focus);
        }
        return true;
    }
    return false;
}

// True while an IME composition is in progress in this edit, so Enter
// can commit the composition instead of triggering Wake. imm32 is loaded
// dynamically to avoid another link dependency.
bool isComposing(HWND hwnd) {
    using ImmGetContextFn = HIMC(WINAPI *)(HWND);
    using ImmGetCompositionStringFn = LONG(WINAPI *)(HIMC, DWORD, LPVOID, DWORD);
    using ImmReleaseContextFn = BOOL(WINAPI *)(HWND, HIMC);
    static const HMODULE imm32 = LoadLibraryW(L"imm32.dll");
    static const auto getContext =
        imm32 ? reinterpret_cast<ImmGetContextFn>(GetProcAddress(imm32, "ImmGetContext"))
              : nullptr;
    static const auto getComposition = imm32 ? reinterpret_cast<ImmGetCompositionStringFn>(
                                                   GetProcAddress(imm32, "ImmGetCompositionStringW"))
                                             : nullptr;
    static const auto releaseContext =
        imm32 ? reinterpret_cast<ImmReleaseContextFn>(GetProcAddress(imm32, "ImmReleaseContext"))
              : nullptr;
    if (!getContext || !getComposition || !releaseContext) return false;
    HIMC context = getContext(hwnd);
    if (!context) return false;
    const LONG length = getComposition(context, GCS_COMPSTR, nullptr, 0);
    releaseContext(hwnd, context);
    return length > 0;
}

// The form edits are ES_MULTILINE (see centerEditText), so Enter must be
// routed to the default Wake action instead of inserting a newline.
LRESULT CALLBACK editSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                  UINT_PTR, DWORD_PTR) {
    if (msg == WM_KEYDOWN && wParam == VK_RETURN && !isComposing(hwnd)) {
        if (gWindow && gWake && IsWindowEnabled(gWake))
            PostMessageW(gWindow, WM_COMMAND, MAKEWPARAM(IdWake, BN_CLICKED), LPARAM(gWake));
        return 0;
    }
    if (msg == WM_CHAR && (wParam == L'\r' || wParam == L'\n')) return 0;
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, editSubclassProc, 1);
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

// Hover state for the owner-drawn buttons.
LRESULT CALLBACK buttonSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                    UINT_PTR, DWORD_PTR) {
    if (msg == WM_MOUSEMOVE && gHotButton != hwnd) {
        HWND old = gHotButton;
        gHotButton = hwnd;
        if (old) InvalidateRect(old, nullptr, FALSE);
        InvalidateRect(hwnd, nullptr, FALSE);
        TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);
    } else if (msg == WM_MOUSELEAVE && gHotButton == hwnd) {
        gHotButton = nullptr;
        InvalidateRect(hwnd, nullptr, FALSE);
    }
    if (msg == WM_NCDESTROY) {
        if (gHotButton == hwnd) gHotButton = nullptr;
        RemoveWindowSubclass(hwnd, buttonSubclassProc, 2);
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}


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
    std::wstring w = windowText(edit);
    // The form edits are multiline for vertical centering (see
    // centerEditText), so pasted text can contain line breaks; a target
    // field is one line, so strip CR/LF before validating/saving.
    w.erase(std::remove_if(w.begin(), w.end(),
                           [](wchar_t c) { return c == L'\r' || c == L'\n'; }),
            w.end());
    return w;
}
void setStatus(const std::wstring &text) { SetWindowTextW(gStatus, text.c_str()); }

void notifyEntriesChanged() {
    if (gOwner && IsWindow(gOwner))
        PostMessageW(gOwner, kWolEntriesChangedMessage, 0, 0);
}

// Vertically center the one line of text in a form edit.
//
// A single-line EDIT ignores the top of its EM_SETRECT formatting
// rectangle (measured: 24px box, tmHeight 12, requested top 5, text
// stayed at top 2), so the text hugged the top edge. An ES_MULTILINE
// edit does apply the top, but the drawn text lands 2px below the
// requested rectangle top (measured: requested 5, text at 7). The form
// edits are therefore ES_MULTILINE|ES_AUTOHSCROLL (no ES_WANTRETURN, and
// editSubclassProc routes Enter to Wake), and the request is shifted up
// by that 2px so the text itself is centered:
//   desired text top = (boxHeight - tmHeight) / 2
//   requested top    = desired text top - 2
// At 96 DPI the edit is 26px tall (30px field minus the 2px insets) and
// Segoe UI 13 has tmHeight 17: desired top (26-17)/2 = 4, request 2,
// text drawn at 4..21, center 12.5 against the box center 13.
// Call after WM_SETFONT.
void centerEditText(HWND edit) {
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
    const int boxHeight = int(rc.bottom - rc.top);
    const int desiredTop = (boxHeight - int(tm.tmHeight)) / 2;
    const int requestTop = std::max(0, desiredTop - 2);
    RECT fmt{spx(8), requestTop, std::max(spx(8), int(rc.right) - spx(8)), int(rc.bottom)};
    SendMessageW(edit, EM_SETRECT, 0, LPARAM(&fmt));
}

// Inset so read-only multi-line text does not hug the field border.
// Requested top spx(4) draws at spx(4)+2 (see centerEditText).
void padMultiLineEdit(HWND edit) {
    RECT rc{};
    GetClientRect(edit, &rc);
    RECT fmt{spx(10), spx(4), std::max(spx(10), int(rc.right) - spx(10)),
             std::max(spx(4), int(rc.bottom) - spx(4))};
    SendMessageW(edit, EM_SETRECT, 0, LPARAM(&fmt));
}

void refreshList(int select = -1) {
    SendMessageW(gList, LB_RESETCONTENT, 0, 0);
    for (const auto &t : gTargets) {
        std::wstring line = t.mode == WolMode::Iptime
            ? wide(t.name) + L"  (" + tr(L"ipTIME only ", L"ipTIME 전용 ") +
                  wide(t.address) + L", " + wide(t.mac) + L")"
            : wide(t.name) + L"  (" + wide(t.address) + L":" +
                  wide(wol::formatWolPorts(t.ports)) + L", " + wide(t.mac) + L")";
        SendMessageW(gList, LB_ADDSTRING, 0, LPARAM(line.c_str()));
    }
    if (select >= 0 && select < int(gTargets.size()))
        SendMessageW(gList, LB_SETCURSEL, WPARAM(select), 0);
    EnableWindow(gWake, select >= 0);
    EnableWindow(gDelete, select >= 0);
}

// Show the fields for the chosen wake method: general WoL (address,
// ports, MAC) or ipTIME only (router address, login ID/password, MAC).
void applyMode() {
    if (!gWindow) return;
    SetWindowTextW(gAddressLabel,
                   gIptimeMode ? tr(L"Router", L"공유기 주소") : tr(L"Address", L"주소"));
    SetWindowTextW(gPortLabel,
                   gIptimeMode ? tr(L"Login ID", L"로그인 ID") : tr(L"Ports", L"포트"));
    ShowWindow(gRouterPass, gIptimeMode ? SW_SHOW : SW_HIDE);
    ShowWindow(gPassLabel, gIptimeMode ? SW_SHOW : SW_HIDE);
    InvalidateRect(gWindow, nullptr, FALSE);
}

void fillForm(int index) {
    gEditing = index;
    if (index >= 0 && index < int(gTargets.size())) {
        const auto &t = gTargets[size_t(index)];
        gIptimeMode = t.mode == WolMode::Iptime;
        SetWindowTextW(gName, wide(t.name).c_str());
        SetWindowTextW(gAddress, wide(t.address).c_str());
        SetWindowTextW(gPort, gIptimeMode ? wide(t.routerUser).c_str()
                                          : wide(wol::formatWolPorts(t.ports)).c_str());
        SetWindowTextW(gRouterPass, wide(t.routerPassword).c_str());
        SetWindowTextW(gMac, wide(t.mac).c_str());
    } else {
        gIptimeMode = false;
        SetWindowTextW(gName, L"");
        SetWindowTextW(gAddress, L"");
        SetWindowTextW(gPort, L"9");
        SetWindowTextW(gRouterPass, L"");
        SetWindowTextW(gMac, L"");
    }
    applyMode();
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
    t.mode = gIptimeMode ? WolMode::Iptime : WolMode::Direct;
    t.address = utf8(editText(gAddress));
    t.mac = utf8(editText(gMac));
    if (gIptimeMode) {
        t.ports.clear();
        t.routerUser = utf8(editText(gPort)); // login ID shares the ports field row
        t.routerPassword = utf8(editText(gRouterPass));
    } else {
        std::string portErr;
        if (!wol::parseWolPorts(utf8(editText(gPort)), t.ports, &portErr)) {
            setStatus(wide(portErr));
            return;
        }
    }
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
    notifyEntriesChanged();
    refreshList(index);
    fillForm(index);
    setStatus(gIptimeMode
        ? tr(L"Saved on this PC. The router password is DPAPI-protected.",
             L"이 PC에 저장했습니다. 공유기 비밀번호는 DPAPI로 보호됩니다.")
        : tr(L"Saved on this PC.", L"이 PC에 저장했습니다."));
}

void onDelete() {
    int index = int(SendMessageW(gList, LB_GETCURSEL, 0, 0));
    if (index < 0 || index >= int(gTargets.size())) return;
    gTargets.erase(gTargets.begin() + index);
    if (!persist()) return;
    notifyEntriesChanged();
    refreshList(-1);
    fillForm(-1);
    setStatus(tr(L"Deleted.", L"삭제했습니다."));
}

void onWake() {
    int index = int(SendMessageW(gList, LB_GETCURSEL, 0, 0));
    if (index < 0 || index >= int(gTargets.size())) return;
    const WolTarget t = gTargets[size_t(index)];
    EnableWindow(gWake, FALSE);
    setStatus(t.mode == WolMode::Iptime
                  ? tr(L"Asking the ipTIME router to wake...", L"ipTIME 공유기에 깨우기를 요청하는 중...")
                  : tr(L"Sending wake packet...", L"깨우기 신호를 보내는 중..."));
    std::thread([t] {
        std::string err, resolved;
        int status = 0;
        bool ok = t.mode == WolMode::Iptime
            ? sendWolViaIptime(t.address, t.routerUser, t.routerPassword, t.mac, &err, &status)
            : sendWolTarget(t.address, t.ports, t.mac, &err, &status, &resolved);
        std::wstring text = !ok ? wide(err)
            : t.mode == WolMode::Iptime
                ? wide(t.name) + tr(L": asked the ipTIME router to wake",
                                    L": ipTIME 공유기에 깨우기 요청 완료")
                : wide(t.name) + tr(L": wake packet sent to ", L": 깨우기 신호 전송 (") +
                      wide(resolved) + L":" + wide(wol::formatWolPorts(t.ports)) +
                      (gKorean ? L")" : L"");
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
        if (!a.driverExposesMagic) {
            text += L"\r\n";
            text += tr(L"This driver does not expose WakeOnMagicPacket",
                       L"이 드라이버는 WakeOnMagicPacket 속성을 제공하지 않습니다");
            if (!a.driverProvider.empty()) text += L" (" + a.driverProvider + L")";
            text += tr(L". Registry values may be ignored by an inbox driver; "
                       L"install the official vendor (e.g. Realtek) driver, then "
                       L"press Refresh and turn WoL on again.",
                       L". 기본 드라이버는 레지스트리 값을 무시할 수 있습니다. "
                       L"Realtek 등 제조사 정식 드라이버를 설치한 뒤 새로고침하고 "
                       L"다시 켜세요.");
        }
    }
    if (!gLastSetupResult.empty()) {
        if (!text.empty()) text += L"\r\n\r\n";
        text += gLastSetupResult;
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
                if (!text.empty()) text += L"\r\n";
                std::wstring detail =
                    p2 == std::wstring::npos ? L"" : line.substr(p2 + 1);
                text += std::wstring(stepName(key));
                if (kind == L"OK") {
                    text += tr(L": done", L": 완료");
                    if (!detail.empty()) text += L" (" + detail + L")";
                } else if (kind == L"WARN") {
                    // Registry value written, but the driver never
                    // registered the keyword (inbox driver): it may be
                    // ignored until the official vendor driver is in.
                    text += tr(L": registry value written, but this driver does "
                               L"not expose WakeOnMagicPacket and may ignore it. "
                               L"Install the official vendor (e.g. Realtek) "
                               L"driver, then turn WoL on again.",
                               L": 레지스트리 값은 썼지만 이 드라이버가 "
                               L"WakeOnMagicPacket 속성을 제공하지 않아 무시될 수 "
                               L"있습니다. Realtek 등 제조사 정식 드라이버를 "
                               L"설치한 뒤 다시 켜세요.");
                    if (!detail.empty()) text += L"\r\n  " + detail;
                } else {
                    text += tr(L": failed", L": 실패");
                    if (!detail.empty()) text += L" (" + detail + L")";
                }
            }
            text += tr(L"\r\nBIOS/UEFI WoL must also be on (see Help).",
                       L"\r\nBIOS/UEFI WoL도 켜져 있어야 합니다(도움말 참고).");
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
               L"이름, 주소(호스트명/DDNS/IP), 포트(기본 9, 여러 개는 쉼표로 구분해 "
               L"40007, 40009처럼 입력), MAC 주소를 입력해 항목을 "
               L"추가하세요. 항목은 이 클라이언트에만 저장됩니다. MAC 주소는 깨울 PC에서 "
               L"명령 프롬프트에 ipconfig /all 을 입력하면 '물리적 주소'로 확인할 수 "
               L"있습니다. 하이픈 형식(34-5A-60-05-92-C4) 그대로 붙여넣어도 되고, "
               L"콜론·구분자 없는 12자리·점 형식도 됩니다.\r\n"
               L"\r\n"
               L"4) 외부에서 깨우기 (공유기 포트포워딩)\r\n"
               L"집 밖에서 깨우려면 공유기에 UDP 포트포워딩 규칙이 필요합니다. 깨우기 "
               L"신호는 UDP 7번과 9번, 그리고 항목에 입력한 모든 포트로 함께 "
               L"보내지지만, 포트포워딩은 포트마다 따로 필요합니다. 예를 들어 외부 "
               L"40007을 내부 7로, 외부 40009를 내부 9로 연결하고 항목 포트 칸에 "
               L"'40007, 40009'라고 입력하면 두 경로 모두로 신호가 갑니다. 보통은 "
               L"외부 포트 하나를 내부 IP 깨울 PC 주소(또는 브로드캐스트 "
               L"192.168.0.255)의 내부 포트 9로 연결하면 충분합니다. 항목 주소에는 "
               L"공유기 외부 IP나 "
               L"DDNS 주소를 넣습니다. 집 안 방송이나 피어 중계로 깨울 때는 "
               L"포트포워딩이 필요 없습니다.\r\n"
               L"\r\n"
               L"5) ipTIME 전용\r\n"
               L"방식에서 'ipTIME 전용'을 선택하고 공유기 주소(예: 192.168.0.1:88), "
               L"공유기 로그인 ID/비밀번호, 대상 MAC을 입력하세요. 공유기가 직접 깨우므로 "
               L"포트포워딩이 필요 없고, MAC이 공유기 WOL 목록에 등록되어 있어야 하며 "
               L"로그인 캡차는 꺼져 있어야 합니다. 비밀번호는 이 PC에 DPAPI로 보호되어 "
               L"저장됩니다.\r\n"
               L"\r\n"
               L"6) 같은 LAN의 켜진 tailremote로 깨우기\r\n"
               L"같은 네트워크에 켜져 있는 tailremote 기기가 있으면, 그 기기의 피어 목록에서 "
               L"오프라인 PC를 깨울 수 있습니다. 이 경우 포트포워딩이 필요 없습니다.\r\n"
               L"\r\n"
               L"7) 안 깨질 때 점검\r\n"
               L"- BIOS/UEFI WoL이 켜져 있는지\r\n"
               L"- 빠른 시작이 꺼져 있는지 (켜져 있으면 종료 후 깨우기가 안 될 수 있음)\r\n"
               L"- 유선 케이블이 연결돼 있고 어댑터 표시등이 켜져 있는지\r\n"
               L"- 공유기가 브로드캐스트 전달을 막는지, PC가 꺼진 뒤 ARP 정보가 만료돼 "
               L"신호가 닿지 않는지\r\n"
               L"- 이중 NAT나 CGNAT 환경에서는 외부 포트포워딩이 동작하지 않을 수 있음\r\n"
               L"- 절전(S3)에서는 깨워지지만 완전 종료(S5)에서는 BIOS 설정에 따라 다름\r\n"
               L"- 상태에 '드라이버가 속성을 제공하지 않는다'고 나오면 마이크로소프트 "
               L"기본 드라이버인 경우가 많습니다. Realtek 등 제조사 정식 드라이버를 "
               L"설치해야 WakeOnMagicPacket 설정이 적용됩니다";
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
           L"Enter a name, address (hostname/DDNS/IP), ports (default 9; separate "
           L"several with commas, e.g. 40007, 40009), and MAC "
           L"address. Entries are stored on this client only. Find the MAC on the "
           L"target PC with ipconfig /all ('Physical Address'); the hyphen form "
           L"(34-5A-60-05-92-C4) can be pasted as-is, and colon, plain 12-digit, "
           L"and dot forms are accepted too.\r\n"
           L"\r\n"
           L"4) Wake from outside (router port forwarding)\r\n"
           L"The wake signal is sent to UDP ports 7 and 9 plus every port in "
           L"your entry, but port forwarding is needed per port. For example, "
           L"forward external 40007 to internal 7 and external 40009 to internal "
           L"9, and enter '40007, 40009' in the entry ports field. Usually one "
           L"rule is enough: external port = entry port, internal IP = the "
           L"sleeping PC (or broadcast 192.168.0.255), internal port 9. "
           L"Use the router's external IP or DDNS name as the entry address. "
           L"Waking by LAN broadcast or peer relay needs no forwarding.\r\n"
           L"\r\n"
           L"5) ipTIME only\r\n"
           L"Choose 'ipTIME only' as the method and enter the router address "
           L"(e.g. 192.168.0.1:88), router login ID/password, and target MAC. "
           L"The router wakes the PC itself, so no port forwarding is needed; "
           L"the MAC must be registered in the router WOL list and login captcha "
           L"must be off. The password is stored DPAPI-protected on this PC.\r\n"
           L"\r\n"
           L"6) Wake via an awake tailremote peer\r\n"
           L"If another tailremote device is awake on the same LAN, wake the offline PC "
           L"from its peer list. No port forwarding is needed then.\r\n"
           L"\r\n"
           L"7) If it does not wake\r\n"
           L"- BIOS/UEFI WoL enabled?\r\n"
           L"- Fast Startup off? (it can block wake after shutdown)\r\n"
           L"- Wired cable connected and adapter LED on?\r\n"
           L"- Router blocking broadcast, or ARP entry expired while the PC was off?\r\n"
           L"- Double NAT / CGNAT can make external port forwarding impossible\r\n"
           L"- Sleep (S3) usually wakes; full shutdown (S5) depends on BIOS settings\r\n"
           L"- If the status says the driver does not expose the property, it is "
           L"often the Microsoft inbox driver; install the official vendor "
           L"(e.g. Realtek) driver so WakeOnMagicPacket can take effect";
}

LRESULT CALLBACK helpProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_PAINT) {
        paintHelp(hwnd);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX || msg == WM_CTLCOLORSTATIC)
        return ctlColor(msg, wParam, lParam);
    if (msg == WM_DRAWITEM && drawItem(lParam)) return TRUE;
    if (msg == WM_COMMAND && (LOWORD(wParam) == IdHelpClose || LOWORD(wParam) == IDCANCEL)) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY) {
        if (gHelpWindow == hwnd) {
            gHelpWindow = nullptr;
            gHelpText = nullptr;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void openHelp(HWND owner) {
    if (gHelpWindow && IsWindow(gHelpWindow)) {
        SetForegroundWindow(gHelpWindow);
        return;
    }
    UINT dpi = owner ? GetDpiForWindow(owner) : GetDpiForSystem();
    if (!gTheme.font) ensureTheme(dpi); // normally ensured by the main window
    gHelpLayout = computeHelpLayout(gTheme.dpi);
    auto px = [dpi](int v) { return MulDiv(v, int(dpi), 96); };
    WNDCLASSW wc{};
    wc.lpfnWndProc = helpProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"TailRemoteWolHelpFork";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr; // WM_PAINT fills the themed background
    RegisterClassW(&wc);
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT rc{0, 0, px(488), px(554)}; // client area
    AdjustWindowRectExForDpi(&rc, style, FALSE, WS_EX_DLGMODALFRAME, dpi);
    const int w = int(rc.right - rc.left), h = int(rc.bottom - rc.top);
    RECT ownerRect{};
    if (owner) GetWindowRect(owner, &ownerRect);
    int x = owner ? ownerRect.left + (ownerRect.right - ownerRect.left - w) / 2 : CW_USEDEFAULT;
    int y = owner ? ownerRect.top + px(20) : CW_USEDEFAULT;
    if (owner) clampToWorkArea(owner, x, y, w, h);
    gHelpWindow = CreateWindowExW(WS_EX_DLGMODALFRAME, L"TailRemoteWolHelpFork",
                                  tr(L"Wake-on-LAN help", L"WoL 도움말"), style, x, y, w, h,
                                  owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!gHelpWindow) return;
    applyTitleBarTheme(gHelpWindow);
    const int inset = fieldInset();
    const RECT &field = gHelpLayout.text;
    gHelpText = CreateWindowExW(
        0, L"EDIT", helpText(),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
            ES_AUTOVSCROLL,
        field.left + inset, field.top + inset, int(field.right - field.left) - inset * 2,
        int(field.bottom - field.top) - inset * 2, gHelpWindow, HMENU(INT_PTR(-1)),
        GetModuleHandleW(nullptr), nullptr);
    SendMessageW(gHelpText, WM_SETFONT, WPARAM(gTheme.font), TRUE);
    clipFieldCorners(gHelpText, field);
    padMultiLineEdit(gHelpText);
    applyControlTheme(gHelpText);
    HWND close = CreateWindowExW(0, L"BUTTON", tr(L"Close", L"닫기"),
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, px(368),
                                 px(504), px(104), px(34), gHelpWindow,
                                 HMENU(INT_PTR(IdHelpClose)), GetModuleHandleW(nullptr),
                                 nullptr);
    SendMessageW(close, WM_SETFONT, WPARAM(gTheme.font), TRUE);
    SetWindowSubclass(close, buttonSubclassProc, 2, 0);
    SendMessageW(gHelpWindow, DM_SETDEFID, IdHelpClose, 0);
    ShowWindow(gHelpWindow, SW_SHOW);
    SetForegroundWindow(gHelpWindow);
}

LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_PAINT:
        paintMain(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORSTATIC:
        return ctlColor(msg, wParam, lParam);
    case WM_DRAWITEM:
        if (drawItem(lParam)) return TRUE;
        return FALSE;
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED: {
        // Light/dark switched while open: rebuild colors/brushes (fonts
        // are unchanged at the same DPI) and repaint everything.
        ensureTheme(gTheme.dpi);
        applyTitleBarTheme(hwnd);
        for (HWND control : {gList, gName, gAddress, gPort, gMac, gRouterPass, gAdapter, gSetupStatus,
                             gHelpText})
            applyControlTheme(control);
        InvalidateRect(hwnd, nullptr, TRUE);
        if (gHelpWindow && IsWindow(gHelpWindow)) {
            applyTitleBarTheme(gHelpWindow);
            InvalidateRect(gHelpWindow, nullptr, TRUE);
        }
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        int code = HIWORD(wParam);
        if (code == EN_SETFOCUS || code == EN_KILLFOCUS || code == LBN_SETFOCUS ||
            code == LBN_KILLFOCUS || code == CBN_SETFOCUS || code == CBN_KILLFOCUS) {
            InvalidateRect(hwnd, nullptr, FALSE); // repaint focus borders
            return 0;
        }
        if (id == IdList && code == LBN_SELCHANGE) {
            int index = int(SendMessageW(gList, LB_GETCURSEL, 0, 0));
            fillForm(index);
            EnableWindow(gWake, index >= 0);
            EnableWindow(gDelete, index >= 0);
        } else if (id == IdList && code == LBN_DBLCLK) {
            onWake();
        } else if (id == IdModeDirect || id == IdModeIptime) {
            const bool iptime = id == IdModeIptime;
            if (iptime != gIptimeMode) {
                gIptimeMode = iptime;
                // The shared field row changes meaning; reset it.
                SetWindowTextW(gPort, iptime ? L"" : L"9");
                applyMode();
            }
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
            // Full result (incl. long failure messages) goes to the
            // scrollable WoL settings box, not the 3-line footer.
            gLastSetupResult = *payload;
            setStatus(tr(L"WoL setup result is shown in the settings box above.",
                         L"WoL 설정 결과는 위 설정 칸에 표시됩니다."));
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
            gModeDirect = gModeIptime = gRouterPass = nullptr;
            gAddressLabel = gPortLabel = gPassLabel = nullptr;
            gWake = gSave = gDelete = gNew = gStatus = nullptr;
            gAdapter = gSetupStatus = nullptr;
            gSetupOn = gSetupOff = gSetupRefresh = gHelp = nullptr;
            gHotButton = nullptr;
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

void openWolTargetsPanel(HWND owner, bool korean, int selectIndex, bool newEntry) {
    gKorean = korean;
    gOwner = owner;
    if (gWindow && IsWindow(gWindow)) {
        gTargets = loadClientWolTargets();
        int select = newEntry ? -1 : selectIndex;
        refreshList(select);
        fillForm(select);
        if (newEntry && gName) SetFocus(gName);
        SetForegroundWindow(gWindow);
        return;
    }
    UINT dpi = owner ? GetDpiForWindow(owner) : GetDpiForSystem();
    ensureTheme(dpi);
    gLayout = computeLayout(dpi);
    auto px = [dpi](int v) { return MulDiv(v, int(dpi), 96); };

    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClassName;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr; // WM_PAINT fills the themed background
    RegisterClassW(&wc);        // harmless if already registered

    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT rc{0, 0, px(488), px(708)}; // client area, see computeLayout()
    AdjustWindowRectExForDpi(&rc, style, FALSE, WS_EX_DLGMODALFRAME, dpi);
    const int w = int(rc.right - rc.left), h = int(rc.bottom - rc.top);
    RECT ownerRect{};
    if (owner) GetWindowRect(owner, &ownerRect);
    int x = owner ? ownerRect.left + (ownerRect.right - ownerRect.left - w) / 2 : CW_USEDEFAULT;
    int y = owner ? ownerRect.top + px(40) : CW_USEDEFAULT;
    if (owner) clampToWorkArea(owner, x, y, w, h);
    gWindow = CreateWindowExW(WS_EX_DLGMODALFRAME, kClassName,
                              tr(L"Wake-on-LAN targets", L"WoL 깨우기 항목"), style, x, y, w, h,
                              owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!gWindow) return;
    applyTitleBarTheme(gWindow);

    const int inset = fieldInset();
    auto setFont = [](HWND c, HFONT font) { SendMessageW(c, WM_SETFONT, WPARAM(font), TRUE); };
    // Section header / field label on a card. Label height equals the
    // field height and SS_CENTERIMAGE centers the text on the same
    // center line as the edit text.
    auto label = [&](const wchar_t *text, int lx, int ly, int width, int height, HFONT font) {
        HWND c = makeControl(gWindow, L"STATIC", text, SS_LEFT | SS_CENTERIMAGE, px(lx), px(ly),
                             px(width), px(height), -1);
        setFont(c, font);
        return c;
    };
    // Flat multiline edit inset inside its parent-painted field border.
    // ES_MULTILINE is what makes EM_SETRECT centering work (see
    // centerEditText); Enter is routed to Wake by the subclass.
    auto edit = [&](const RECT &field, int id) {
        HWND c = makeControl(gWindow, L"EDIT", L"",
                             WS_TABSTOP | ES_MULTILINE | ES_AUTOHSCROLL, field.left + inset,
                             field.top + inset, int(field.right - field.left) - inset * 2,
                             int(field.bottom - field.top) - inset * 2, id);
        setFont(c, gTheme.font);
        clipFieldCorners(c, field);
        centerEditText(c);
        SetWindowSubclass(c, editSubclassProc, 1, 0);
        applyControlTheme(c);
        return c;
    };
    auto button = [&](const wchar_t *text, int bx, int by, int width, int height, int id,
                      bool primary = false) {
        HWND c = makeControl(gWindow, L"BUTTON", text, WS_TABSTOP | BS_OWNERDRAW, px(bx),
                             px(by), px(width), px(height), id);
        setFont(c, primary ? gTheme.fontSemi : gTheme.font);
        SetWindowSubclass(c, buttonSubclassProc, 2, 0);
        return c;
    };

    // Card 1: saved targets + entry form. Inner area x32..456.
    // LBS_NOINTEGRALHEIGHT keeps the list at its exact 100px inner height
    // (4 rows of 25) instead of snapping down to 3 rows.
    label(tr(L"Saved targets", L"저장된 항목"), 32, 28, 424, 20, gTheme.fontHeader);
    gList = makeControl(gWindow, L"LISTBOX", L"",
                        WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_OWNERDRAWFIXED |
                            LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT,
                        gLayout.list.left + inset, gLayout.list.top + inset,
                        int(gLayout.list.right - gLayout.list.left) - inset * 2,
                        int(gLayout.list.bottom - gLayout.list.top) - inset * 2, IdList);
    setFont(gList, gTheme.font);
    clipFieldCorners(gList, gLayout.list);
    SendMessageW(gList, LB_SETITEMHEIGHT, 0, spx(25));
    applyControlTheme(gList);
    label(tr(L"Name", L"이름"), 32, 168, 84, 30, gTheme.font);
    gName = edit(gLayout.name, IdName);
    label(tr(L"Method", L"방식"), 32, 204, 84, 30, gTheme.font);
    gModeDirect = button(tr(L"General WoL", L"일반 WoL"), 124, 204, 160, 30, IdModeDirect);
    gModeIptime = button(tr(L"ipTIME only", L"ipTIME 전용"), 292, 204, 160, 30, IdModeIptime);
    gAddressLabel = label(tr(L"Address", L"주소"), 32, 240, 84, 30, gTheme.font);
    gAddress = edit(gLayout.address, IdAddress);
    gPortLabel = label(tr(L"Ports", L"포트"), 32, 276, 84, 30, gTheme.font);
    gPort = edit(gLayout.port, IdPort);
    label(tr(L"MAC", L"MAC 주소"), 252, 276, 56, 30, gTheme.font);
    gMac = edit(gLayout.mac, IdMac);
    gPassLabel = label(tr(L"Password", L"비밀번호"), 32, 312, 84, 30, gTheme.font);
    // Password field: ES_PASSWORD only works on single-line edits, and
    // a single-line edit ignores EM_SETRECT top (see centerEditText),
    // so the control itself is font-height and centered in the field.
    gRouterPass = makeControl(gWindow, L"EDIT", L"",
                              WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
                              gLayout.routerPass.left + inset,
                              gLayout.routerPass.top + spx(6),
                              int(gLayout.routerPass.right - gLayout.routerPass.left) - inset * 2,
                              spx(18), IdRouterPass);
    setFont(gRouterPass, gTheme.font);
    SendMessageW(gRouterPass, EM_SETPASSWORDCHAR, WPARAM(L'\u25CF'), 0);
    {
        RECT fmt{spx(8), 0, std::max(spx(8), int(gLayout.routerPass.right - gLayout.routerPass.left) - spx(16)), spx(18)};
        SendMessageW(gRouterPass, EM_SETRECT, 0, LPARAM(&fmt));
    }
    SetWindowSubclass(gRouterPass, editSubclassProc, 1, 0);
    applyControlTheme(gRouterPass);
    gWake = button(tr(L"Wake", L"깨우기"), 32, 348, 98, 32, IdWake, true);
    gSave = button(tr(L"Add", L"추가"), 138, 348, 98, 32, IdSave);
    gDelete = button(tr(L"Delete", L"삭제"), 244, 348, 98, 32, IdDelete);
    gNew = button(tr(L"New", L"새 항목"), 350, 348, 106, 32, IdNew);

    // Card 2: this PC's WoL settings. The combo keeps its themed face
    // (no parent-painted border); CB_SETITEMHEIGHT -1 spx(24) makes its
    // closed height spx(30) at 96 DPI, matching the field rows.
    label(tr(L"This PC's Wake-on-LAN settings", L"이 PC의 WoL 설정"), 32, 420, 424, 20,
          gTheme.fontHeader);
    gAdapter = makeControl(gWindow, L"COMBOBOX", L"",
                           WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, px(32), px(450), px(424),
                           px(220), IdAdapter); // height = dropdown list height
    setFont(gAdapter, gTheme.font);
    SendMessageW(gAdapter, CB_SETITEMHEIGHT, WPARAM(-1), spx(24));
    SendMessageW(gAdapter, CB_SETITEMHEIGHT, 0, spx(28));
    applyControlTheme(gAdapter);
    gSetupStatus = makeControl(gWindow, L"EDIT", L"",
                               WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                               gLayout.setup.left + inset, gLayout.setup.top + inset,
                               int(gLayout.setup.right - gLayout.setup.left) - inset * 2,
                               int(gLayout.setup.bottom - gLayout.setup.top) - inset * 2, -1);
    setFont(gSetupStatus, gTheme.fontSmall);
    clipFieldCorners(gSetupStatus, gLayout.setup);
    padMultiLineEdit(gSetupStatus);
    applyControlTheme(gSetupStatus);
    gSetupOn = button(tr(L"Turn WoL on", L"WoL 설정 켜기"), 32, 586, 132, 32, IdSetupOn, true);
    gSetupOff = button(tr(L"Turn off", L"끄기"), 172, 586, 88, 32, IdSetupOff);
    gSetupRefresh = button(tr(L"Refresh", L"새로고침"), 268, 586, 104, 32, IdSetupRefresh);
    gHelp = button(tr(L"Help", L"도움말"), 380, 586, 76, 32, IdHelp);

    // Footer: status text on the background, Close at the right edge.
    gStatus = makeControl(gWindow, L"STATIC",
                          tr(L"Entries are stored on this PC only.",
                             L"항목은 이 PC에만 저장됩니다."),
                          SS_LEFT, px(16), px(646), px(340), px(46), IdStatus); // up to 3 lines
    setFont(gStatus, gTheme.fontSmall);
    button(tr(L"Close", L"닫기"), 368, 653, 104, 34, IdClose);

    SendMessageW(gWindow, DM_SETDEFID, IdWake, 0); // Enter = Wake
    gTargets = loadClientWolTargets();
    {
        int select = newEntry ? -1 : selectIndex;
        refreshList(select);
        fillForm(select);
        if (newEntry) SetFocus(gName);
    }
    refreshSetup();
    ShowWindow(gWindow, SW_SHOW);
    SetForegroundWindow(gWindow);
}

namespace {
// Card feedback for wakes sent from the main panel (not the editor).
struct CardFeedback {
    std::wstring text;
    bool error = false;
    ULONGLONG expiresAt = 0;
};
std::vector<CardFeedback> gCardFeedback;
std::vector<bool> gCardWaking;
} // namespace

std::vector<WolPanelEntry> wolPanelEntries() {
    // Cache by file write time + size so the panel can call this on
    // every layout without re-reading the file each time.
    static std::vector<WolPanelEntry> cache;
    static FILETIME cacheTime{};
    static DWORD cacheSize = 0;
    static bool cacheValid = false;
    WIN32_FILE_ATTRIBUTE_DATA attr{};
    bool haveAttr = GetFileAttributesExW(clientWolTargetsPath().c_str(),
                                         GetFileExInfoStandard, &attr) != FALSE;
    if (cacheValid && haveAttr &&
        CompareFileTime(&attr.ftLastWriteTime, &cacheTime) == 0 &&
        attr.nFileSizeLow == cacheSize)
        return cache;
    if (cacheValid && !haveAttr && cache.empty())
        return cache;
    cache.clear();
    for (const auto &t : loadClientWolTargets()) {
        WolPanelEntry entry{wide(t.name), wide(t.address),
                            wide(wol::formatWolPorts(t.ports)), wide(t.mac), L""};
        if (t.mode == WolMode::Iptime)
            entry.subtitle = L"ipTIME 전용 · " + wide(t.address) + L" · " + wide(t.mac);
        cache.push_back(std::move(entry));
    }
    cacheTime = haveAttr ? attr.ftLastWriteTime : FILETIME{};
    cacheSize = haveAttr ? attr.nFileSizeLow : 0;
    cacheValid = true;
    return cache;
}

void wakeWolPanelEntry(HWND owner, bool korean, int index) {
    auto entries = loadClientWolTargets();
    if (index < 0 || index >= int(entries.size())) return;
    if (int(gCardWaking.size()) <= index) {
        gCardWaking.resize(size_t(index) + 1, false);
        gCardFeedback.resize(size_t(index) + 1);
    }
    if (gCardWaking[size_t(index)]) return;
    gCardWaking[size_t(index)] = true;
    gCardFeedback[size_t(index)] = {};
    const WolTarget t = entries[size_t(index)];
    std::thread([owner, korean, index, t] {
        std::string err, resolved;
        int status = 0;
        bool ok = t.mode == WolMode::Iptime
            ? sendWolViaIptime(t.address, t.routerUser, t.routerPassword, t.mac, &err, &status)
            : sendWolTarget(t.address, t.ports, t.mac, &err, &status, &resolved);
        std::wstring text = !ok ? wide(err)
            : t.mode == WolMode::Iptime
                ? (korean ? L"ipTIME 공유기에 깨우기 요청 완료"
                          : L"Asked the ipTIME router to wake")
                : (korean ? L"깨우기 신호 전송 (" : L"Wake packet sent to ") +
                      wide(resolved) + L":" + wide(wol::formatWolPorts(t.ports)) +
                      (korean ? L")" : L"");
        if (int(gCardFeedback.size()) <= index) {
            gCardFeedback.resize(size_t(index) + 1);
            gCardWaking.resize(size_t(index) + 1, false);
        }
        gCardWaking[size_t(index)] = false;
        gCardFeedback[size_t(index)] = {text, !ok, GetTickCount64() + 5000};
        if (owner && IsWindow(owner))
            PostMessageW(owner, kWolWakeDoneMessage, WPARAM(index), 0);
    }).detach();
}

bool wolPanelWaking(int index) {
    return index >= 0 && index < int(gCardWaking.size()) && gCardWaking[size_t(index)];
}

bool wolPanelFeedback(int index, std::wstring &textOut, bool &errorOut) {
    if (index < 0 || index >= int(gCardFeedback.size())) return false;
    const auto &fb = gCardFeedback[size_t(index)];
    if (fb.text.empty() || GetTickCount64() >= fb.expiresAt) return false;
    textOut = fb.text;
    errorOut = fb.error;
    return true;
}

bool deleteWolPanelEntry(int index, std::wstring *errorOut) {
    auto entries = loadClientWolTargets();
    if (index < 0 || index >= int(entries.size())) return false;
    entries.erase(entries.begin() + index);
    std::string err;
    if (!saveClientWolTargets(entries, &err)) {
        if (errorOut) *errorOut = wide(err);
        return false;
    }
    if (index < int(gCardFeedback.size())) {
        gCardFeedback.erase(gCardFeedback.begin() + index);
        gCardWaking.erase(gCardWaking.begin() + index);
    }
    return true;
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
