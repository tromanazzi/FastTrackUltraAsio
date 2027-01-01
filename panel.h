// SPDX-License-Identifier: GPL-3.0-only
// Settings (HKCU) and the control panel window.
#pragma once
#include <windows.h>
#include <cwchar>
#include <initializer_list>

struct Settings { DWORD depth = 4, log = 0, monitor = 0; };  // monitor: 0 keep, 1 off, 2 on
static const wchar_t* kSettingsKey = L"Software\\FTU Open ASIO";

inline Settings loadSettings() {
    Settings s;
    auto read = [](const wchar_t* n, DWORD& v) {
        DWORD x = 0, size = sizeof x;
        if (!RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, n, RRF_RT_REG_DWORD, nullptr, &x, &size)) v = x;
    };
    read(L"Depth", s.depth); read(L"Log", s.log); read(L"Monitor", s.monitor);
    if (s.depth < 2 || s.depth > 16) s.depth = 4;
    return s;
}
inline void saveSettings(const Settings& s) {
    auto write = [](const wchar_t* n, DWORD v) {
        RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, n, REG_DWORD, &v, sizeof v);
    };
    write(L"Depth", s.depth); write(L"Log", s.log); write(L"Monitor", s.monitor);
}

inline LRESULT CALLBACK panelProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    int* result = reinterpret_cast<int*>(GetWindowLongPtrW(w, GWLP_USERDATA));
    if (result && m == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
        *result = LOWORD(wp);
        return 0;
    }
    if (result && m == WM_CLOSE) { *result = IDCANCEL; return 0; }
    return DefWindowProcW(w, m, wp, lp);
}

// Returns true if the user pressed OK.
inline bool showPanel(HINSTANCE module, HWND parent, Settings& s) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = panelProc;
    wc.hInstance = module;
    wc.lpszClassName = L"FtuAsioPanel";
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    RegisterClassW(&wc);  // fails harmlessly if already registered
    HWND w = CreateWindowExW(WS_EX_DLGMODALFRAME, wc.lpszClassName, L"FTU Open ASIO",
                             WS_CAPTION | WS_SYSMENU | WS_VISIBLE, 200, 200, 420, 240,
                             parent, nullptr, module, nullptr);
    if (!w) return false;
    auto add = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int cx, int cy, int id) {
        HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, cx, cy, w,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), module, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        return c;
    };
    add(L"STATIC", L"USB queue (ms)", 0, 20, 23, 150, 20, 0);
    HWND depth = add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 180, 20, 200, 300, 100);
    for (int i = 2; i <= 16; ++i) {
        wchar_t t[8];
        std::swprintf(t, 8, L"%d", i);
        SendMessageW(depth, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t));
    }
    SendMessageW(depth, CB_SETCURSEL, s.depth - 2, 0);
    add(L"STATIC", L"Direct monitoring", 0, 20, 63, 150, 20, 0);
    HWND mon = add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 180, 60, 200, 200, 101);
    for (const wchar_t* t : {L"Leave card as it is", L"Off", L"Inputs to outputs 1-2"})
        SendMessageW(mon, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t));
    SendMessageW(mon, CB_SETCURSEL, s.monitor, 0);
    HWND log = add(L"BUTTON", L"Log glitches to %TEMP%\\ftu_asio.log", BS_AUTOCHECKBOX | WS_TABSTOP,
                   20, 100, 360, 24, 102);
    SendMessageW(log, BM_SETCHECK, s.log ? BST_CHECKED : BST_UNCHECKED, 0);
    add(L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 200, 150, 85, 28, IDOK);
    add(L"BUTTON", L"Cancel", WS_TABSTOP, 295, 150, 85, 28, IDCANCEL);

    int result = 0;
    SetWindowLongPtrW(w, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&result));
    if (parent) EnableWindow(parent, FALSE);
    MSG msg;
    while (!result && GetMessageW(&msg, nullptr, 0, 0) > 0)
        if (!IsDialogMessageW(w, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    if (result == IDOK) {
        s.depth = static_cast<DWORD>(SendMessageW(depth, CB_GETCURSEL, 0, 0)) + 2;
        s.monitor = static_cast<DWORD>(SendMessageW(mon, CB_GETCURSEL, 0, 0));
        s.log = SendMessageW(log, BM_GETCHECK, 0, 0) == BST_CHECKED;
    }
    if (parent) EnableWindow(parent, TRUE);
    DestroyWindow(w);
    return result == IDOK;
}
