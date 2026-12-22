#include "PanelState.h"
#include "PasswordAuth.h"
#include <cwchar>
#include <thread>

namespace panel_ui {

DialogState dialogs{};

// --- Direct Port Popover ---

void applyPortFromPopover() {
    if (!dialogs.portWindow || dialogs.portApplying)
        return;
    auto txt = getText(dialogs.portEdit);
    wchar_t *end = nullptr;
    auto portVal = std::wcstoul(txt.c_str(), &end, 10);
    if (txt.empty() || *end != L'\0' || portVal < 1024 || portVal > 65535 || portVal == 7443 || portVal == 17581) {
        dialogs.portHintText = T(tv::i18n::Key::DirectInvalidPort);
        dialogs.portHintError = true;
        InvalidateRect(dialogs.portWindow, nullptr, FALSE);
        return;
    }
    if (portVal == model.directPort) {
        DestroyWindow(dialogs.portWindow);
        return;
    }
    dialogs.portApplying = true;
    model.directPort = portVal;
    render();
    DestroyWindow(dialogs.portWindow);
    auto doc = tv::MutJsonDoc::object();
    doc.root().set("port", int(portVal));
    sendDirectAction(doc.dump());
}

namespace {

void drawPrimaryPopoverButton(const DRAWITEMSTRUCT &d) {
    ensureD2D();
    if (!theme.d2dRT) return;
    RECT r = d.rcItem;
    int bw = std::max(1L, r.right - r.left), bh = std::max(1L, r.bottom - r.top);
    HDC mem = CreateCompatibleDC(d.hDC);
    HBITMAP bmp = CreateCompatibleBitmap(d.hDC, bw, bh);
    auto oldBmp = SelectObject(mem, bmp);
    RECT lr{0, 0, bw, bh};

    theme.d2dRT->BindDC(mem, &lr);
    theme.d2dRT->BeginDraw();
    theme.d2dRT->SetTransform(D2D1::Matrix3x2F::Identity());
    theme.d2dRT->Clear(d2dColor(theme.card));

    bool hot = (d.hwndItem == hotButton);
    bool pressed = (d.itemState & ODS_SELECTED) != 0;
    COLORREF topC = pressed ? RGB(32, 96, 212) : hot ? RGB(48, 120, 242) : RGB(45, 117, 240);
    COLORREF botC = pressed ? RGB(40, 106, 224) : hot ? RGB(66, 138, 252) : RGB(58, 130, 246);
    fillGradientButton(0.0f, 0.0f, float(bw), float(bh), pxf(8.0f), topC, botC, pressed ? 0.08f : 0.16f);
    drawText(getText(d.hwndItem), theme.fmtSemiBold.Get(), 0.0f, 0.0f, float(bw), float(bh), theme.accentText,
             DWRITE_TEXT_ALIGNMENT_CENTER);
    theme.d2dRT->EndDraw();

    BitBlt(d.hDC, r.left, r.top, bw, bh, mem, 0, 0, SRCCOPY);
    if ((d.itemState & ODS_FOCUS) && !(d.itemState & ODS_NOFOCUSRECT)) {
        RECT focus = r;
        InflateRect(&focus, -px(4), -px(4));
        DrawFocusRect(d.hDC, &focus);
    }
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void applyPopoverDwmStyle(HWND w) {
    BOOL dark = theme.darkMode ? TRUE : FALSE;
    DwmSetWindowAttribute(w, 20, &dark, sizeof dark);
    DWORD corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(w, 33, &corner, sizeof corner);
    COLORREF border = theme.line;
    DwmSetWindowAttribute(w, 34, &border, sizeof border);
}

void paintPortPopover(HWND w) {
    ensureD2D();
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(w, &ps);
    RECT cr{};
    GetClientRect(w, &cr);
    int cw = std::max(1L, cr.right), ch = std::max(1L, cr.bottom);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, cw, ch);
    auto oldBmp = SelectObject(mem, bmp);

    if (theme.d2dRT) {
        RECT lr{0, 0, cw, ch};
        theme.d2dRT->BindDC(mem, &lr);
        theme.d2dRT->BeginDraw();
        theme.d2dRT->SetTransform(D2D1::Matrix3x2F::Identity());
        theme.d2dRT->Clear(d2dColor(theme.card));

        float pad = pxf(14.0f);
        drawText(T(tv::i18n::Key::DirectPortPopoverTitle), theme.fmtSemiBold.Get(), pad, pxf(12.0f),
                 float(cw) - pad * 2.0f, pxf(18.0f), theme.ink);

        // Rounded frame behind portEdit
        fillRoundRect(pad, pxf(36.0f), pxf(122.0f), pxf(28.0f), pxf(7.0f), theme.bg, theme.line, 1.0f, 1.0f);

        std::wstring hint = dialogs.portHintText.empty() ? T(tv::i18n::Key::DirectPortHint) : dialogs.portHintText;
        if (theme.dwFactory && theme.fmtSmall) {
            ComPtr<IDWriteTextLayout> layout;
            if (SUCCEEDED(theme.dwFactory->CreateTextLayout(hint.c_str(), UINT32(hint.size()), theme.fmtSmall.Get(),
                                                            float(cw) - pad * 2.0f, pxf(34.0f), &layout))) {
                layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
                auto br = makeBrush(dialogs.portHintError ? RGB(224, 68, 62) : theme.muted);
                theme.d2dRT->DrawTextLayout(D2D1::Point2F(pad, pxf(72.0f)), layout.Get(), br.Get(),
                                            D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        }
        theme.d2dRT->EndDraw();
    }

    BitBlt(dc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(w, &ps);
}

void layoutPortControls(HWND w, int s) {
    auto dpx = [s](int n) { return MulDiv(n, s * theme.textScale, 9600); };
    HFONT nextMono = CreateFontW(-dpx(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_NATURAL_QUALITY, DEFAULT_PITCH,
                                 L"Consolas");
    if (nextMono) {
        if (dialogs.portEdit) SendMessageW(dialogs.portEdit, WM_SETFONT, (WPARAM)nextMono, TRUE);
        if (dialogs.portMonoFont) DeleteObject(dialogs.portMonoFont);
        dialogs.portMonoFont = nextMono;
    }
    auto mv = [&](HWND h, int x, int y, int cw, int ch) {
        if (h) MoveWindow(h, dpx(x), dpx(y), dpx(cw), dpx(ch), TRUE);
    };
    mv(dialogs.portEdit, 21, 41, 108, 18);
    mv(dialogs.portApplyBtn, 144, 36, 90, 28);
    InvalidateRect(w, nullptr, TRUE);
}
} // namespace

LRESULT CALLBACK portProc(HWND w, UINT msg, WPARAM a, LPARAM b) {
    switch (msg) {
    case WM_CREATE: {
        applyPopoverDwmStyle(w);
        auto curPort = std::to_wstring(model.directPort);
        dialogs.portEdit = CreateWindowExW(0, L"EDIT", curPort.c_str(),
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER | ES_AUTOHSCROLL,
                                           0, 0, 1, 1, w, (HMENU)(INT_PTR)PortEdit, GetModuleHandleW(nullptr), nullptr);
        dialogs.portApplyBtn = CreateWindowExW(0, L"BUTTON", T(tv::i18n::Key::DirectApplyBtn).c_str(),
                                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 1, 1, w,
                                               (HMENU)(INT_PTR)PortApply, GetModuleHandleW(nullptr), nullptr);
        SetWindowSubclass(dialogs.portApplyBtn, hoverProc, 1, 0);
        layoutPortControls(w, GetDpiForWindow(w));
        SendMessageW(dialogs.portEdit, EM_SETSEL, 0, -1);
        SetFocus(dialogs.portEdit);
        return 0;
    }
    case WM_DPICHANGED: {
        auto r = reinterpret_cast<const RECT *>(b);
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER);
        layoutPortControls(w, HIWORD(a));
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        SetBkColor((HDC)a, theme.bg);
        SetTextColor((HDC)a, theme.ink);
        return (LRESULT)theme.surfaceBrush;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paintPortPopover(w);
        return 0;
    case WM_DRAWITEM:
        drawPrimaryPopoverButton(*(DRAWITEMSTRUCT *)b);
        return TRUE;
    case WM_ACTIVATE:
        if (LOWORD(a) == WA_INACTIVE) {
            DestroyWindow(w);
            return 0;
        }
        break;
    case WM_COMMAND:
        if (LOWORD(a) == PortApply && HIWORD(a) == BN_CLICKED) {
            applyPortFromPopover();
            return 0;
        }
        break;
    case WM_DESTROY:
        if (dialogs.portMonoFont) { DeleteObject(dialogs.portMonoFont); dialogs.portMonoFont = nullptr; }
        dialogs.portEdit = nullptr;
        dialogs.portApplyBtn = nullptr;
        dialogs.portWindow = nullptr;
        return 0;
    }
    return DefWindowProcW(w, msg, a, b);
}

void openPortPopover() {
    if (dialogs.portWindow) {
        DestroyWindow(dialogs.portWindow);
        return;
    }
    dialogs.portApplying = false;
    dialogs.portHintText.clear();
    dialogs.portHintError = false;
    RECT pr = controlScreenRect(DirPortPill);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(mainWindow, MONITOR_DEFAULTTONEAREST), &mi);
    int w = px(248), h = px(110);
    int x = std::clamp<int>(pr.left, mi.rcWork.left + 6, mi.rcWork.right - w - 6);
    int y = pr.bottom + px(6);
    if (y + h > mi.rcWork.bottom - 6)
        y = std::max<int>(mi.rcWork.top + 6, pr.top - h - px(6));
    dialogs.portWindow = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, portClass, L"", WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
                                         x, y, w, h, mainWindow, nullptr, GetModuleHandleW(nullptr), nullptr);
}

// --- Remote Password Popover ---

// These strings are not in the locale blobs; Korean and English are bundled here.
std::wstring passwordText(const wchar_t *english, const wchar_t *korean) {
    return model.language == "ko" ? korean : english;
}

namespace {

void wipeWide(std::wstring &s) {
    if (!s.empty()) SecureZeroMemory(s.data(), s.size() * sizeof(wchar_t));
    s.clear();
}

void setPasswordHint(std::wstring text, bool error) {
    dialogs.passwordHintText = std::move(text);
    dialogs.passwordHintError = error;
    if (dialogs.passwordWindow) InvalidateRect(dialogs.passwordWindow, nullptr, FALSE);
}

void paintPasswordPopover(HWND w) {
    ensureD2D();
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(w, &ps);
    RECT cr{};
    GetClientRect(w, &cr);
    int cw = std::max(1L, cr.right), ch = std::max(1L, cr.bottom);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, cw, ch);
    auto oldBmp = SelectObject(mem, bmp);

    if (theme.d2dRT) {
        RECT lr{0, 0, cw, ch};
        theme.d2dRT->BindDC(mem, &lr);
        theme.d2dRT->BeginDraw();
        theme.d2dRT->SetTransform(D2D1::Matrix3x2F::Identity());
        theme.d2dRT->Clear(d2dColor(theme.card));

        float pad = pxf(14.0f);
        drawText(passwordText(L"Remote password", L"원격 접속 비밀번호"), theme.fmtSemiBold.Get(), pad, pxf(12.0f),
                 float(cw) - pad * 2.0f, pxf(18.0f), theme.ink);

        // Rounded frames behind the two password fields
        fillRoundRect(pad, pxf(36.0f), float(cw) - pad * 2.0f, pxf(28.0f), pxf(7.0f), theme.bg, theme.line, 1.0f, 1.0f);
        fillRoundRect(pad, pxf(70.0f), float(cw) - pad * 2.0f, pxf(28.0f), pxf(7.0f), theme.bg, theme.line, 1.0f, 1.0f);

        std::wstring hint = dialogs.passwordHintText.empty()
            ? passwordText(L"At least 8 characters. Saving closes existing remote connections.",
                           L"8자 이상. 저장하면 기존 원격 연결이 종료됩니다.")
            : dialogs.passwordHintText;
        if (theme.dwFactory && theme.fmtSmall) {
            ComPtr<IDWriteTextLayout> layout;
            if (SUCCEEDED(theme.dwFactory->CreateTextLayout(hint.c_str(), UINT32(hint.size()), theme.fmtSmall.Get(),
                                                            float(cw) - pad * 2.0f, pxf(34.0f), &layout))) {
                layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
                auto br = makeBrush(dialogs.passwordHintError ? RGB(224, 68, 62) : theme.muted);
                theme.d2dRT->DrawTextLayout(D2D1::Point2F(pad, pxf(104.0f)), layout.Get(), br.Get(),
                                            D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        }
        theme.d2dRT->EndDraw();
    }

    BitBlt(dc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(w, &ps);
}

void layoutPasswordControls(HWND w, int s) {
    auto dpx = [s](int n) { return MulDiv(n, s * theme.textScale, 9600); };
    HFONT next = CreateFontW(-dpx(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_NATURAL_QUALITY, DEFAULT_PITCH,
                             L"Segoe UI");
    if (next) {
        for (HWND edit : {dialogs.passwordNew, dialogs.passwordConfirm})
            if (edit) SendMessageW(edit, WM_SETFONT, (WPARAM)next, TRUE);
        if (dialogs.passwordFont) DeleteObject(dialogs.passwordFont);
        dialogs.passwordFont = next;
    }
    auto mv = [&](HWND h, int x, int y, int cw, int ch) {
        if (h) MoveWindow(h, dpx(x), dpx(y), dpx(cw), dpx(ch), TRUE);
    };
    mv(dialogs.passwordNew, 21, 41, 226, 18);
    mv(dialogs.passwordConfirm, 21, 75, 226, 18);
    mv(dialogs.passwordApplyBtn, 164, 142, 90, 28);
    InvalidateRect(w, nullptr, TRUE);
}

} // namespace

void applyPasswordFromPopover() {
    if (!dialogs.passwordWindow || dialogs.passwordApplying)
        return;
    auto first = getText(dialogs.passwordNew), second = getText(dialogs.passwordConfirm);
    const bool same = first == second;
    std::string utf8 = same ? tv::i18n::toUtf8(first) : std::string();
    wipeWide(first);
    wipeWide(second);
    if (!same) {
        setPasswordHint(passwordText(L"The two passwords do not match.", L"두 비밀번호가 일치하지 않습니다."), true);
        return;
    }
    if (utf8.size() < TR_PASSWORD_MIN || utf8.size() > TR_PASSWORD_MAX) {
        if (!utf8.empty()) SecureZeroMemory(utf8.data(), utf8.size());
        setPasswordHint(passwordText(L"Use at least 8 characters.", L"8자 이상 입력하세요."), true);
        return;
    }
    dialogs.passwordApplying = true;
    EnableWindow(dialogs.passwordApplyBtn, FALSE);
    setPasswordHint(passwordText(L"Saving…", L"저장 중…"), false);
    HWND popup = dialogs.passwordWindow;
    // Argon2 takes a moment, so hash off the UI thread. Only the verifier leaves this process.
    std::thread([popup, secret = std::move(utf8)]() mutable {
        char record[TR_AUTH_RECORD_CAP]{};
        bool saved = tr_password_hash(secret.data(), secret.size(), record) && postPassword(record);
        SecureZeroMemory(secret.data(), secret.size());
        PostMessageW(popup, passwordDone, saved ? 1 : 0, 0);
    }).detach();
}

LRESULT CALLBACK passwordProc(HWND w, UINT msg, WPARAM a, LPARAM b) {
    switch (msg) {
    case WM_CREATE: {
        applyPopoverDwmStyle(w);
        const DWORD editStyle = WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL;
        dialogs.passwordNew = CreateWindowExW(0, L"EDIT", L"", editStyle, 0, 0, 1, 1, w,
                                              (HMENU)(INT_PTR)PasswordNew, GetModuleHandleW(nullptr), nullptr);
        dialogs.passwordConfirm = CreateWindowExW(0, L"EDIT", L"", editStyle, 0, 0, 1, 1, w,
                                                  (HMENU)(INT_PTR)PasswordConfirm, GetModuleHandleW(nullptr), nullptr);
        dialogs.passwordApplyBtn = CreateWindowExW(0, L"BUTTON", passwordText(L"Save", L"저장").c_str(),
                                                   WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 1, 1, w,
                                                   (HMENU)(INT_PTR)PasswordApply, GetModuleHandleW(nullptr), nullptr);
        for (HWND edit : {dialogs.passwordNew, dialogs.passwordConfirm})
            SendMessageW(edit, EM_SETLIMITTEXT, TR_PASSWORD_MAX, 0);
        const std::wstring cueNew = passwordText(L"New password", L"새 비밀번호");
        const std::wstring cueConfirm = passwordText(L"Confirm password", L"비밀번호 확인");
        SendMessageW(dialogs.passwordNew, EM_SETCUEBANNER, TRUE, (LPARAM)cueNew.c_str());
        SendMessageW(dialogs.passwordConfirm, EM_SETCUEBANNER, TRUE, (LPARAM)cueConfirm.c_str());
        SetWindowSubclass(dialogs.passwordApplyBtn, hoverProc, 1, 0);
        layoutPasswordControls(w, GetDpiForWindow(w));
        SetFocus(dialogs.passwordNew);
        return 0;
    }
    case WM_DPICHANGED: {
        auto r = reinterpret_cast<const RECT *>(b);
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER);
        layoutPasswordControls(w, HIWORD(a));
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        SetBkColor((HDC)a, theme.bg);
        SetTextColor((HDC)a, theme.ink);
        return (LRESULT)theme.surfaceBrush;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paintPasswordPopover(w);
        return 0;
    case WM_DRAWITEM:
        drawPrimaryPopoverButton(*(DRAWITEMSTRUCT *)b);
        return TRUE;
    case WM_ACTIVATE:
        if (LOWORD(a) == WA_INACTIVE) {
            DestroyWindow(w);
            return 0;
        }
        break;
    case WM_COMMAND:
        if (LOWORD(a) == PasswordApply && HIWORD(a) == BN_CLICKED) {
            applyPasswordFromPopover();
            return 0;
        }
        break;
    case passwordDone:
        dialogs.passwordApplying = false;
        if (a) {
            DestroyWindow(w);
            refresh();
            return 0;
        }
        EnableWindow(dialogs.passwordApplyBtn, TRUE);
        setPasswordHint(passwordText(L"Could not save. Check that the host is running.",
                                     L"저장하지 못했습니다. 호스트가 실행 중인지 확인하세요."), true);
        return 0;
    case WM_DESTROY:
        // Clear the typed text before the edit controls go away.
        for (HWND edit : {dialogs.passwordNew, dialogs.passwordConfirm})
            if (edit) SetWindowTextW(edit, L"");
        if (dialogs.passwordFont) { DeleteObject(dialogs.passwordFont); dialogs.passwordFont = nullptr; }
        dialogs.passwordNew = nullptr;
        dialogs.passwordConfirm = nullptr;
        dialogs.passwordApplyBtn = nullptr;
        dialogs.passwordWindow = nullptr;
        dialogs.passwordApplying = false;
        return 0;
    }
    return DefWindowProcW(w, msg, a, b);
}

void openPasswordPopover() {
    if (dialogs.passwordWindow) {
        DestroyWindow(dialogs.passwordWindow);
        return;
    }
    dialogs.passwordApplying = false;
    dialogs.passwordHintText.clear();
    dialogs.passwordHintError = false;
    RECT pr = controlScreenRect(FooterPassword);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(mainWindow, MONITOR_DEFAULTTONEAREST), &mi);
    int w = px(268), h = px(182);
    int x = std::clamp<int>(pr.left, mi.rcWork.left + 6, mi.rcWork.right - w - 6);
    // The control sits in the footer, so open upward.
    int y = pr.top - h - px(6);
    if (y < mi.rcWork.top + 6)
        y = std::min<int>(pr.bottom + px(6), mi.rcWork.bottom - h - 6);
    dialogs.passwordWindow = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, passwordClass, L"",
                                             WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN, x, y, w, h, mainWindow, nullptr,
                                             GetModuleHandleW(nullptr), nullptr);
}

// --- Virtual Display Driver Install Dialog ---

namespace {
void paintVddDialog(HWND w) {
    ensureD2D();
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(w, &ps);
    RECT cr{};
    GetClientRect(w, &cr);
    int cw = std::max(1L, cr.right), ch = std::max(1L, cr.bottom);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, cw, ch);
    auto oldBmp = SelectObject(mem, bmp);

    if (theme.d2dRT) {
        RECT lr{0, 0, cw, ch};
        theme.d2dRT->BindDC(mem, &lr);
        theme.d2dRT->BeginDraw();
        theme.d2dRT->SetTransform(D2D1::Matrix3x2F::Identity());
        theme.d2dRT->Clear(d2dColor(theme.card));

        auto edgeBr = makeBrush(theme.line, theme.highContrast ? 1.0f : theme.darkMode ? 0.85f : 1.0f);
        theme.d2dRT->DrawRectangle(D2D1::RectF(0.5f, 0.5f, float(cw) - 0.5f, float(ch) - 0.5f), edgeBr.Get(), 1.0f);

        float iconSz = pxf(38.0f);
        drawBrandIcon(pxf(20.0f), pxf(20.0f), iconSz, iconSz);

        float textX = pxf(72.0f);
        float textW = float(cw) - textX - pxf(20.0f);
        drawText(T(tv::i18n::Key::VddDialogTitle), theme.fmtHost.Get(), textX, pxf(18.0f), textW, pxf(22.0f), theme.ink);

        ComPtr<IDWriteTextLayout> bodyLayout;
        auto bodyStr = T(tv::i18n::Key::VddDialogBody);
        if (theme.fmtRegular &&
            SUCCEEDED(theme.dwFactory->CreateTextLayout(bodyStr.c_str(), UINT32(bodyStr.size()),
                                                        theme.fmtRegular.Get(), textW, pxf(48.0f), &bodyLayout))) {
            bodyLayout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
            bodyLayout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, pxf(18.5f), pxf(14.5f));
            auto br = makeBrush(theme.muted);
            theme.d2dRT->DrawTextLayout(D2D1::Point2F(textX, pxf(44.0f)), bodyLayout.Get(), br.Get(),
                                        D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        auto statusStr = dialogs.vddStatusLbl ? getText(dialogs.vddStatusLbl) : L"";
        if (!statusStr.empty()) {
            float statusW = dialogs.vddBusy ? (float(cw) - pxf(40.0f)) : (float(cw) - pxf(230.0f));
            drawText(statusStr, theme.fmtSmall.Get(), pxf(20.0f), pxf(102.0f), statusW, pxf(24.0f), theme.accent);
        }

        theme.d2dRT->EndDraw();
    }

    BitBlt(dc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(w, &ps);
}

void drawVddButton(const DRAWITEMSTRUCT &d) {
    ensureD2D();
    if (!theme.d2dRT) return;
    RECT r = d.rcItem;
    int bw = std::max(1L, r.right - r.left), bh = std::max(1L, r.bottom - r.top);
    HDC mem = CreateCompatibleDC(d.hDC);
    HBITMAP bmp = CreateCompatibleBitmap(d.hDC, bw, bh);
    auto oldBmp = SelectObject(mem, bmp);
    RECT lr{0, 0, bw, bh};

    theme.d2dRT->BindDC(mem, &lr);
    theme.d2dRT->BeginDraw();
    theme.d2dRT->SetTransform(D2D1::Matrix3x2F::Identity());
    theme.d2dRT->Clear(d2dColor(theme.card));

    bool primary = (d.CtlID == VddInstall);
    bool hot = (d.hwndItem == hotButton);
    bool pressed = (d.itemState & ODS_SELECTED) != 0;
    bool enabled = !(d.itemState & ODS_DISABLED);
    COLORREF fg = !enabled ? theme.muted : primary ? theme.accentText : theme.ink;

    if (primary && enabled) {
        COLORREF topC = pressed ? RGB(32, 96, 212) : hot ? RGB(48, 120, 242) : RGB(45, 117, 240);
        COLORREF botC = pressed ? RGB(40, 106, 224) : hot ? RGB(66, 138, 252) : RGB(58, 130, 246);
        fillGradientButton(0.0f, 0.0f, float(bw), float(bh), pxf(8.0f), topC, botC, pressed ? 0.08f : 0.16f);
    } else {
        COLORREF fill = !enabled ? theme.bg : pressed ? theme.tint : hot ? theme.btnHover : theme.bg;
        COLORREF edge = !enabled ? theme.line : hot ? theme.muted : theme.line;
        fillRoundRect(0.0f, 0.0f, float(bw), float(bh), pxf(8.0f), fill, edge, 1.0f, 1.0f);
    }
    drawText(getText(d.hwndItem), theme.fmtSemiBold.Get(), 0.0f, 0.0f, float(bw), float(bh), fg,
             DWRITE_TEXT_ALIGNMENT_CENTER);
    theme.d2dRT->EndDraw();

    BitBlt(d.hDC, r.left, r.top, bw, bh, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void layoutVddControls(HWND w, int s) {
    auto dpx = [s](int n) { return MulDiv(n, s * theme.textScale, 9600); };
    RECT cr{};
    GetClientRect(w, &cr);
    int cw = cr.right, ch = cr.bottom;
    int btnH = dpx(32), pad = dpx(20), gap = dpx(8);
    int installW = dpx(104), cancelW = dpx(78);
    int btnY = ch - pad - btnH;
    if (dialogs.vddInstallBtn) MoveWindow(dialogs.vddInstallBtn, cw - pad - installW, btnY, installW, btnH, TRUE);
    if (dialogs.vddCancelBtn) MoveWindow(dialogs.vddCancelBtn, cw - pad - installW - gap - cancelW, btnY, cancelW, btnH, TRUE);
    InvalidateRect(w, nullptr, TRUE);
}
} // namespace

LRESULT CALLBACK vddProc(HWND w, UINT msg, WPARAM a, LPARAM b) {
    switch (msg) {
    case WM_CREATE: {
        BOOL dark = theme.darkMode ? TRUE : FALSE;
        DwmSetWindowAttribute(w, 20, &dark, sizeof dark);
        DWORD corner = 2; // DWMWCP_ROUND
        DwmSetWindowAttribute(w, 33, &corner, sizeof corner);

        dialogs.vddStatusLbl = CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 1, 1, w, nullptr,
                                               GetModuleHandleW(nullptr), nullptr);
        dialogs.vddCancelBtn = CreateWindowExW(0, L"BUTTON", T(tv::i18n::Key::VddCancelBtn).c_str(),
                                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 1, 1, w,
                                               (HMENU)(INT_PTR)VddCancel, GetModuleHandleW(nullptr), nullptr);
        dialogs.vddInstallBtn = CreateWindowExW(0, L"BUTTON", T(tv::i18n::Key::VddInstallBtn).c_str(),
                                                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 1, 1, w,
                                                (HMENU)(INT_PTR)VddInstall, GetModuleHandleW(nullptr), nullptr);
        SetWindowSubclass(dialogs.vddCancelBtn, hoverProc, 1, 0);
        SetWindowSubclass(dialogs.vddInstallBtn, hoverProc, 1, 0);
        layoutVddControls(w, GetDpiForWindow(w));
        return 0;
    }
    case WM_NCHITTEST: {
        LRESULT hit = DefWindowProcW(w, msg, a, b);
        return hit == HTCLIENT ? HTCAPTION : hit;
    }
    case WM_SIZE:
        layoutVddControls(w, GetDpiForWindow(w));
        return 0;
    case WM_DPICHANGED: {
        auto r = reinterpret_cast<const RECT *>(b);
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER);
        layoutVddControls(w, HIWORD(a));
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paintVddDialog(w);
        return 0;
    case WM_DRAWITEM:
        drawVddButton(*(DRAWITEMSTRUCT *)b);
        return TRUE;
    case WM_COMMAND: {
        int id = LOWORD(a), code = HIWORD(a);
        if (code != BN_CLICKED)
            break;
        if (id == VddCancel && !dialogs.vddBusy) {
            DestroyWindow(w);
            return 0;
        }
        if (id == VddInstall && !dialogs.vddBusy) {
            dialogs.vddBusy = true;
            EnableWindow(dialogs.vddInstallBtn, FALSE);
            EnableWindow(dialogs.vddCancelBtn, FALSE);
            ShowWindow(dialogs.vddInstallBtn, SW_HIDE);
            ShowWindow(dialogs.vddCancelBtn, SW_HIDE);
            SetWindowTextW(dialogs.vddStatusLbl, T(tv::i18n::Key::VddDownloading).c_str());
            InvalidateRect(w, nullptr, FALSE);
            UpdateWindow(w);
            HWND owner = mainWindow;
            HWND dlg = w;
            std::thread([owner, dlg] {
                auto res = std::make_unique<tv::vdd::InstallResult>(
                    tv::vdd::downloadAndInstallDriver(dlg, 1920, 1080, true, [owner](const std::string &stage) {
                        WPARAM code = (stage == "downloading") ? 0 : (stage == "verifying") ? 1 : 2;
                        PostMessageW(owner, vddStageMsg, code, 0);
                    }));
                if (PostMessageW(owner, vddInstallDone, 0, (LPARAM)res.get()))
                    res.release();
            }).detach();
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        if (dialogs.vddBusy)
            return 0;
        DestroyWindow(w);
        return 0;
    case WM_DESTROY:
        dialogs.vddStatusLbl = nullptr;
        dialogs.vddInstallBtn = nullptr;
        dialogs.vddCancelBtn = nullptr;
        dialogs.vddWindow = nullptr;
        return 0;
    }
    return DefWindowProcW(w, msg, a, b);
}

void openVddDialog() {
    if (dialogs.vddWindow) {
        SetForegroundWindow(dialogs.vddWindow);
        return;
    }
    RECT r{};
    GetWindowRect(mainWindow, &r);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(mainWindow, MONITOR_DEFAULTTONEAREST), &mi);
    int w = std::min<int>(px(372), mi.rcWork.right - mi.rcWork.left);
    int h = std::min<int>(px(148), mi.rcWork.bottom - mi.rcWork.top);
    int x = std::clamp<int>((r.left + r.right - w) / 2, mi.rcWork.left, mi.rcWork.right - w);
    int y = std::clamp<int>((r.top + r.bottom - h) / 2, mi.rcWork.top, mi.rcWork.bottom - h);
    dialogs.vddWindow = CreateWindowExW(WS_EX_TOOLWINDOW, vddClass, L"",
                                        WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN, x, y, w, h, mainWindow, nullptr,
                                        GetModuleHandleW(nullptr), nullptr);
}

// --- Software Update ---

void startUpdateCheck(bool manual) {
    static ULONGLONG lastCheckedAtMs = 0;
    const ULONGLONG now = GetTickCount64();
    if (!manual && lastCheckedAtMs && now - lastCheckedAtMs < 300000) return;
    if (dialogs.updateCheckBusy) {
        dialogs.updateCheckManualPending |= manual;
        return;
    }
    if (dialogs.updateApplyBusy ||
        model.updateState == "downloading" || model.updateState == "verifying" || model.updateState == "installing")
        return;
    lastCheckedAtMs = now;
    dialogs.updateCheckBusy = true;
    dialogs.updateCheckManualPending = false;
    HWND owner = mainWindow;
    std::string lang = model.language;
    std::string skipped = model.skippedUpdateVersion;
    std::thread([owner, lang, manual, skipped] {
        bool hostReachable = false;
        auto result = std::make_unique<tv::updater::CheckResult>();
        if (auto hostDoc = requestHostUpdateCheck(manual, hostReachable)) {
            auto root = hostDoc->root();
            result->ok = root.boolean("ok", false);
            result->updateAvailable = root.boolean("updateAvailable", false);
            result->currentVersion = root.str("currentVersion", tv::updater::currentVersion());
            result->error = root.str("error");
            if (auto u = root["update"]; u.isObject()) {
                result->info.version = u.str("available");
                result->info.notes = u.str("notes");
            }
        } else if (!hostReachable) {
            *result = tv::updater::checkForUpdates(lang, manual, skipped);
        } else {
            result->currentVersion = tv::updater::currentVersion();
            result->error = "Host update check failed.";
        }
        if (PostMessageW(owner, updateChecked, manual ? 1 : 0, (LPARAM)result.get()))
            result.release();
    }).detach();
}

void promptAvailableUpdate() {
    if (dialogs.updatePromptOpen || dialogs.updateApplyBusy || model.updateState != "available")
        return;
    dialogs.updatePromptOpen = true;
    const std::string verStr = model.updateAvailable.empty() && dialogs.activeUpdateInfo
                                   ? dialogs.activeUpdateInfo->version
                                   : model.updateAvailable;
    const std::string notesStr = model.updateNotes.empty() && dialogs.activeUpdateInfo
                                     ? dialogs.activeUpdateInfo->notes
                                     : model.updateNotes;
    const std::wstring appTitle = T(tv::i18n::Key::AppTitle);
    std::wstring instruction = T(tv::i18n::Key::UpdateAvailableTitle);
    if (!verStr.empty())
        instruction += L" (v" + tv::i18n::toWide(verStr) + L")";
    const std::wstring content = tv::i18n::toWide(notesStr);
    const std::wstring updateNowLabel = T(tv::i18n::Key::UpdateNowBtn);
    const std::wstring updateLaterLabel = T(tv::i18n::Key::UpdateLaterBtn);

    constexpr int kBtnUpdateNow = 1001;
    constexpr int kBtnUpdateLater = 1002;
    TASKDIALOG_BUTTON buttons[2] = {
        {kBtnUpdateNow, updateNowLabel.c_str()},
        {kBtnUpdateLater, updateLaterLabel.c_str()},
    };
    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = mainWindow;
    cfg.hInstance = GetModuleHandleW(nullptr);
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    cfg.pszWindowTitle = appTitle.c_str();
    cfg.pszMainIcon = MAKEINTRESOURCEW(101);
    cfg.pszMainInstruction = instruction.c_str();
    cfg.pszContent = content.empty() ? nullptr : content.c_str();
    cfg.cButtons = 2;
    cfg.pButtons = buttons;
    cfg.nDefaultButton = kBtnUpdateNow;

    int pressed = 0;
    const HRESULT hr = TaskDialogIndirect(&cfg, &pressed, nullptr, nullptr);
    dialogs.updatePromptOpen = false;
    if (SUCCEEDED(hr) && pressed == kBtnUpdateNow && mainWindow && IsWindow(mainWindow) &&
        model.updateState == "available") {
        startUpdateInstall();
    }
}

void startUpdateInstall() {
    if (dialogs.updateApplyBusy) return;
    dialogs.updateApplyBusy = true;
    model.updateState = "downloading";
    model.updateProgress = 0.0;
    render();

    HWND owner = mainWindow;
    auto fallbackInfo = dialogs.activeUpdateInfo;
    std::string lang = model.language;
    DWORD pid = GetCurrentProcessId();
    std::thread([owner, fallbackInfo, lang, pid] {
        bool hostReachable = false;
        auto started = startHostUpdateInstall(true, pid, hostReachable);
        auto result = std::make_unique<tv::updater::ApplyResult>();
        if (started) {
            bool sawInstalling = false;
            tv::updater::ApplyStage lastStage = tv::updater::ApplyStage::Downloading;
            int lastPermille = -1;
            const ULONGLONG deadline = GetTickCount64() + 10ULL * 60ULL * 1000ULL;
            while (GetTickCount64() < deadline) {
                Sleep(250);
                auto stDoc = fetchHostUpdateState();
                if (!stDoc) {
                    if (sawInstalling) {
                        result->ok = true;
                    } else {
                        result->error = "Lost connection to TailRemote host during update.";
                    }
                    break;
                }
                auto upd = stDoc->root()["update"];
                std::string phase = upd.str("state", "idle");
                if (phase == "downloading") {
                    int permille = std::clamp(int(upd.num("progress", 0.0) * 1000.0), 0, 1000);
                    if (lastStage != tv::updater::ApplyStage::Downloading || permille != lastPermille) {
                        lastStage = tv::updater::ApplyStage::Downloading;
                        lastPermille = permille;
                        PostMessageW(owner, updateStageMsg, static_cast<WPARAM>(lastStage), LPARAM(permille));
                    }
                } else if (phase == "verifying" && lastStage != tv::updater::ApplyStage::Verifying) {
                    lastStage = tv::updater::ApplyStage::Verifying;
                    PostMessageW(owner, updateStageMsg, static_cast<WPARAM>(lastStage), 1000);
                } else if (phase == "installing") {
                    sawInstalling = true;
                    if (lastStage != tv::updater::ApplyStage::Installing) {
                        lastStage = tv::updater::ApplyStage::Installing;
                        PostMessageW(owner, updateStageMsg, static_cast<WPARAM>(lastStage), 1000);
                    }
                } else if (phase == "error") {
                    result->error = upd.str("error", "Update failed.");
                    break;
                } else if (phase == "idle" || phase == "available") {
                    if (sawInstalling) {
                        result->ok = true;
                    } else {
                        result->error = "Update did not complete.";
                    }
                    break;
                }
            }
            if (!result->ok && result->error.empty()) {
                result->error = "Update timed out.";
            }
        } else if (!hostReachable) {
            std::optional<tv::updater::UpdateInfo> offlineInfo = fallbackInfo;
            auto refreshed = tv::updater::checkForUpdates(lang, true, "");
            if (refreshed.ok && refreshed.updateAvailable) {
                offlineInfo = std::move(refreshed.info);
            } else if (refreshed.ok) {
                offlineInfo.reset();
                result->error = "No update available.";
            } else if (!offlineInfo) {
                result->error = refreshed.error.empty() ? "No update available." : refreshed.error;
            }
            if (offlineInfo && !offlineInfo->urls.empty() && !offlineInfo->sha256.empty()) {
                *result = tv::updater::downloadAndApplyUpdate(
                    *offlineInfo, true, pid,
                    [owner](tv::updater::ApplyStage st) {
                        PostMessageW(owner, updateStageMsg, static_cast<WPARAM>(st), 0);
                    },
                    [owner](double p) {
                        int permille = std::clamp(int(p * 1000.0), 0, 1000);
                        PostMessageW(owner, updateStageMsg, static_cast<WPARAM>(tv::updater::ApplyStage::Downloading),
                                     LPARAM(permille));
                    });
            }
        } else {
            result->error = "No update available.";
        }
        if (PostMessageW(owner, updateApplied, 0, (LPARAM)result.get()))
            result.release();
    }).detach();
}

} // namespace panel_ui
