#include "AppWindow.h"
#include "AppSettings.h"
#include "Http.h"
#include "LivePrep.h"
#include "LoginFlow.h"
#include "ProfileWriter.h"
#include "PsnAuth.h"
#include "RelayController.h"
#include "TokenStore.h"
#include <commctrl.h>
#include <shellapi.h>
#include <wrl.h>
#include <WebView2.h>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <memory>
#include <thread>
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace vpr {
namespace {
constexpr wchar_t kMainClass[] = L"VeyraRelayMain";
constexpr wchar_t kLoginClass[] = L"VeyraRelayLogin";
constexpr wchar_t kMutexName[] = L"Local\\veyra-psn-relay-app";
constexpr UINT WM_TRAY = WM_APP + 1, WM_RELAY_LINE = WM_APP + 2, WM_CONSOLES = WM_APP + 3, WM_LOGIN_DONE = WM_APP + 4, WM_SHOW_ME = WM_APP + 5;
enum : int { ID_LOGIN = 101, ID_TOGGLE, ID_PREP, ID_ENDSESS, ID_CONSOLE, ID_RUNLOGIN, ID_AUTOSTART, ID_LOG, ID_HEAD, ID_DETAIL, ID_ACCOUNT,
             ID_MENU_OPEN = 201, ID_MENU_TOGGLE, ID_MENU_EXIT };

std::wstring W(const std::string& s) {
    if(s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(n, L'\0'); MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n); return w;
}
std::string U(const std::wstring& w) {
    if(w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0'); WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr); return s;
}
std::filesystem::path appDir() {
    const char* la = std::getenv("LOCALAPPDATA");
    return (la ? std::filesystem::path(la) : std::filesystem::temp_directory_path()) / "veyra-psn-relay";
}
std::wstring exePath() { wchar_t b[MAX_PATH]; GetModuleFileNameW(nullptr, b, MAX_PATH); return b; }
void setRunAtLogin(bool on) {
    HKEY k;
    if(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if(on) { std::wstring v = L"\"" + exePath() + L"\" --tray"; RegSetValueExW(k, L"VeyraRelay", 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()), DWORD((v.size() + 1) * sizeof(wchar_t))); }
    else RegDeleteValueW(k, L"VeyraRelay");
    RegCloseKey(k);
}

// ---- 앱 상태(창 하나뿐이라 전역으로 둔다) ----
struct App {
    HINSTANCE inst = nullptr;
    HWND wnd = nullptr, head = nullptr, detail = nullptr, account = nullptr, loginBtn = nullptr, toggle = nullptr, prep = nullptr, endSess = nullptr, console = nullptr,
         runLogin = nullptr, autoStart = nullptr, log = nullptr;
    HFONT font = nullptr, bigFont = nullptr;
    NOTIFYICONDATAW tray{};
    bool trayAdded = false, trayHintShown = false, quitting = false;
    AppSettings settings;
    std::vector<PsnHost> consoles;
    std::unique_ptr<RelayController> relay;
    // 로그인 창
    HWND loginWnd = nullptr;
    ComPtr<ICoreWebView2Controller> wvController;
    ComPtr<ICoreWebView2> webview;
    std::unique_ptr<HttpClient> loginHttp;
    std::unique_ptr<LoginFlow> loginFlow;
    std::filesystem::path tokenFile() const { return appDir() / "tokens.dat"; }
};
App g;

int dpi(int v) { static int d = 0; if(!d) { HDC dc = GetDC(nullptr); d = GetDeviceCaps(dc, LOGPIXELSY); ReleaseDC(nullptr, dc); } return MulDiv(v, d, 96); }

void addLog(const std::string& line) {
    if(!g.log || line.empty()) return;
    SendMessageW(g.log, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(W(line).c_str()));
    int n = int(SendMessageW(g.log, LB_GETCOUNT, 0, 0));
    while(n > 300) { SendMessageW(g.log, LB_DELETESTRING, 0, 0); --n; }
    SendMessageW(g.log, LB_SETTOPINDEX, n - 1, 0);
}
void refreshStatus() {
    StatusView v = g.relay ? g.relay->view() : StatusView{};
    SetWindowTextW(g.head, W(v.headline).c_str());
    SetWindowTextW(g.detail, W(v.detail).c_str());
    bool on = g.relay && g.relay->running();
    if(!on) EnableWindow(g.toggle, TRUE);
    if(on && !IsWindowEnabled(g.toggle)) { /* 끄는 중 — 글자를 그대로 둔다 */ }
    else SetWindowTextW(g.toggle, on ? L"자동 연결 끄기" : L"자동 연결 켜기");
    EnableWindow(g.prep, on);
    EnableWindow(g.endSess, on);
    EnableWindow(g.console, !on);
    if(g.trayAdded) {
        std::wstring tip = L"Veyra PSN 중계 — " + W(v.headline);
        wcsncpy_s(g.tray.szTip, tip.c_str(), _TRUNCATE);
        g.tray.uFlags = NIF_TIP; Shell_NotifyIconW(NIM_MODIFY, &g.tray);
    }
}
void refreshAccount() {
    bool in = haveSavedLogin(g.tokenFile());
    SetWindowTextW(g.account, in ? L"PSN: 로그인됨" : L"PSN: 로그인이 필요합니다");
    SetWindowTextW(g.loginBtn, in ? L"PSN 다시 로그인" : L"PSN 로그인");
}
void loadConsolesAsync() {
    if(!haveSavedLogin(g.tokenFile())) return;
    HWND w = g.wnd; auto file = g.tokenFile();
    std::thread([w, file] {
        auto* list = new std::vector<PsnHost>; std::string err;
        if(!fetchConsoles(file, *list, err)) { delete list; PostMessageW(w, WM_RELAY_LINE, 0, reinterpret_cast<LPARAM>(new std::string("콘솔 목록을 받지 못했습니다: " + err))); return; }
        PostMessageW(w, WM_CONSOLES, 0, reinterpret_cast<LPARAM>(list));
    }).detach();
}
void fillConsoles() {
    SendMessageW(g.console, CB_RESETCONTENT, 0, 0);
    SendMessageW(g.console, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"자동(계정의 첫 리모트 플레이 콘솔)"));
    int sel = 0;
    for(std::size_t i = 0; i < g.consoles.size(); ++i) {
        std::wstring t = W(g.consoles[i].name) + (g.consoles[i].remotePlay ? L"" : L" (리모트 플레이 꺼짐)");
        SendMessageW(g.console, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t.c_str()));
        if(!g.settings.duid.empty() && g.consoles[i].duid == g.settings.duid) sel = int(i) + 1;
    }
    SendMessageW(g.console, CB_SETCURSEL, sel, 0);
}
void saveSettings() { g.settings.save(appDir() / "settings.json"); }

void startRelay() {
    if(!g.relay) return;
    if(!haveSavedLogin(g.tokenFile())) { MessageBoxW(g.wnd, L"먼저 [PSN 로그인]을 눌러 로그인해 주세요.", L"Veyra PSN 중계", MB_ICONINFORMATION); return; }
    ServeOptions o;
    o.logDir = appDir() / "logs";
    o.duidHex = g.settings.duid;
    o.autoWait = true; // Veyra 가 깨우거나 접속하면 자동으로 켜고, 끊으면 대기로
    auto file = g.tokenFile();
    o.prepare = [file](ServeOptions& x) { return prepareLiveOptions(x, file); };
    g.relay->start(o);
    refreshStatus();
}
void toggleRelay() {
    if(g.relay && g.relay->running()) { g.relay->requestStop(); SetWindowTextW(g.toggle, L"끄는 중…"); EnableWindow(g.toggle, FALSE); }
    else startRelay();
}

// ---- 로그인 창(WebView2) ----
void closeLogin() {
    if(g.wvController) { g.wvController->Close(); g.wvController.Reset(); }
    g.webview.Reset();
    if(g.loginWnd) { HWND w = g.loginWnd; g.loginWnd = nullptr; DestroyWindow(w); }
}
LRESULT CALLBACK loginProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch(m) {
    case WM_SIZE:
        if(g.wvController) { RECT r; GetClientRect(h, &r); g.wvController->put_Bounds(r); }
        return 0;
    case WM_CLOSE: closeLogin(); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
void openLogin() {
    if(g.loginWnd) { SetForegroundWindow(g.loginWnd); return; }
    g.loginHttp = makeCurlHttp();
    g.loginFlow = std::make_unique<LoginFlow>(*g.loginHttp, TokenStore(g.tokenFile()));
    g.loginWnd = CreateWindowExW(0, kLoginClass, L"PSN 로그인 — 로그인하면 이 창은 저절로 닫힙니다", WS_OVERLAPPEDWINDOW,
                                 CW_USEDEFAULT, CW_USEDEFAULT, dpi(520), dpi(720), g.wnd, nullptr, g.inst, nullptr);
    ShowWindow(g.loginWnd, SW_SHOW);
    auto udf = (appDir() / "webview").wstring();
    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, udf.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([](HRESULT res, ICoreWebView2Environment* env) -> HRESULT {
            if(FAILED(res) || !env || !g.loginWnd) { MessageBoxW(g.wnd, L"앱 안 브라우저(WebView2)를 열지 못했습니다. Microsoft Edge WebView2 런타임을 설치해 주세요.", L"Veyra PSN 중계", MB_ICONERROR); closeLogin(); return S_OK; }
            return env->CreateCoreWebView2Controller(g.loginWnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                [](HRESULT r2, ICoreWebView2Controller* ctl) -> HRESULT {
                    if(FAILED(r2) || !ctl || !g.loginWnd) { closeLogin(); return S_OK; }
                    g.wvController = ctl;
                    g.wvController->get_CoreWebView2(&g.webview);
                    RECT rc; GetClientRect(g.loginWnd, &rc); g.wvController->put_Bounds(rc);
                    EventRegistrationToken tok;
                    g.webview->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
                        [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* a) -> HRESULT {
                            LPWSTR uri = nullptr; a->get_Uri(&uri);
                            std::string url = uri ? U(uri) : std::string(); if(uri) CoTaskMemFree(uri);
                            auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                            auto r = g.loginFlow->onNavigate(url, now);
                            if(r.step == LoginStep::Continue) return S_OK;
                            a->put_Cancel(TRUE);
                            PostMessageW(g.wnd, WM_LOGIN_DONE, r.step == LoginStep::Done ? 1 : 0,
                                         reinterpret_cast<LPARAM>(new std::string(r.step == LoginStep::Done ? r.grantedScope : r.error)));
                            return S_OK;
                        }).Get(), &tok);
                    g.webview->Navigate(W(loginUrl()).c_str());
                    return S_OK;
                }).Get());
        }).Get());
    if(FAILED(hr)) { MessageBoxW(g.wnd, L"앱 안 브라우저(WebView2)를 열지 못했습니다. Microsoft Edge WebView2 런타임을 설치해 주세요.", L"Veyra PSN 중계", MB_ICONERROR); closeLogin(); }
}

// ---- 주 창 ----
void showMain() { ShowWindow(g.wnd, SW_SHOW); ShowWindow(g.wnd, SW_RESTORE); SetForegroundWindow(g.wnd); }
void trayMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, ID_MENU_OPEN, L"열기");
    AppendMenuW(m, MF_STRING, ID_MENU_TOGGLE, (g.relay && g.relay->running()) ? L"자동 연결 끄기" : L"자동 연결 켜기");
    if(g.relay && g.relay->running()) { AppendMenuW(m, MF_STRING, ID_PREP, L"지금 연결 준비"); AppendMenuW(m, MF_STRING, ID_ENDSESS, L"세션 끊기"); }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_MENU_EXIT, L"종료");
    POINT p; GetCursorPos(&p); SetForegroundWindow(g.wnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, p.x, p.y, 0, g.wnd, nullptr);
    DestroyMenu(m);
}
HWND ctl(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, HFONT f) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, dpi(x), dpi(y), dpi(w), dpi(h), g.wnd,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g.inst, nullptr);
    SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
    return c;
}
LRESULT CALLBACK mainProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch(m) {
    case WM_COMMAND:
        switch(LOWORD(wp)) {
        case ID_LOGIN: openLogin(); return 0;
        case ID_PREP: if(g.relay && g.relay->running()) g.relay->wakeNow(); return 0;
        case ID_ENDSESS: if(g.relay && g.relay->running()) g.relay->endSession(); return 0;
        case ID_TOGGLE: case ID_MENU_TOGGLE: toggleRelay(); return 0;
        case ID_MENU_OPEN: showMain(); return 0;
        case ID_MENU_EXIT: g.quitting = true; DestroyWindow(h); return 0;
        case ID_CONSOLE:
            if(HIWORD(wp) == CBN_SELCHANGE) {
                int i = int(SendMessageW(g.console, CB_GETCURSEL, 0, 0));
                g.settings.duid = (i > 0 && std::size_t(i) <= g.consoles.size()) ? g.consoles[i - 1].duid : std::string();
                saveSettings();
            }
            return 0;
        case ID_RUNLOGIN:
            g.settings.runAtLogin = SendMessageW(g.runLogin, BM_GETCHECK, 0, 0) == BST_CHECKED;
            setRunAtLogin(g.settings.runAtLogin); saveSettings(); return 0;
        case ID_AUTOSTART:
            g.settings.autoStart = SendMessageW(g.autoStart, BM_GETCHECK, 0, 0) == BST_CHECKED; saveSettings(); return 0;
        }
        break;
    case WM_RELAY_LINE: {
        std::unique_ptr<std::string> line(reinterpret_cast<std::string*>(lp));
        addLog(*line); refreshStatus(); return 0;
    }
    case WM_CONSOLES: {
        std::unique_ptr<std::vector<PsnHost>> list(reinterpret_cast<std::vector<PsnHost>*>(lp));
        g.consoles = *list; fillConsoles(); return 0;
    }
    case WM_LOGIN_DONE: {
        std::unique_ptr<std::string> err(reinterpret_cast<std::string*>(lp));
        closeLogin(); refreshAccount();
        if(wp) {
            std::string line = "PSN 로그인 완료 scope=" + (err->empty() ? std::string("(응답에 없음)") : *err);
            addLog(line);
            // 진단용으로 vpr.log 에도 남긴다(토큰 값은 쓰지 않는다)
            std::error_code ec; std::filesystem::create_directories(appDir() / "logs", ec);
            std::ofstream f(appDir() / "logs" / "vpr.log", std::ios::app); f << "login " << line << "\n";
            loadConsolesAsync();
        }
        else MessageBoxW(h, W("로그인하지 못했습니다.\n" + *err).c_str(), L"Veyra PSN 중계", MB_ICONWARNING);
        return 0;
    }
    case WM_SHOW_ME: showMain(); return 0;
    case WM_TRAY:
        if(LOWORD(lp) == WM_LBUTTONDBLCLK) showMain();
        else if(LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) trayMenu();
        return 0;
    case WM_CLOSE:
        if(!g.quitting && g.trayAdded) {
            ShowWindow(h, SW_HIDE);
            if(!g.trayHintShown) {
                g.trayHintShown = true;
                g.tray.uFlags = NIF_INFO; wcscpy_s(g.tray.szInfoTitle, L"Veyra PSN 중계");
                wcscpy_s(g.tray.szInfo, L"트레이에서 계속 돌고 있습니다. 끝내려면 트레이 아이콘을 오른쪽 클릭해 [종료]를 누르세요.");
                Shell_NotifyIconW(NIM_MODIFY, &g.tray);
            }
            return 0;
        }
        DestroyWindow(h); return 0;
    case WM_DESTROY:
        closeLogin();
        if(g.relay && !g.relay->stopFor(4000)) g.relay.release(); // 안 끝난 스레드가 쓰고 있으니 해제하지 않는다
        if(g.trayAdded) { Shell_NotifyIconW(NIM_DELETE, &g.tray); g.trayAdded = false; }
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
}

void appOut(const std::string& line) {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if(!hOut || hOut == INVALID_HANDLE_VALUE) {
        if(AttachConsole(ATTACH_PARENT_PROCESS)) hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    }
    if(!hOut || hOut == INVALID_HANDLE_VALUE) return;
    std::string s = line + "\r\n"; DWORD n = 0;
    WriteFile(hOut, s.data(), DWORD(s.size()), &n, nullptr);
}

AppArgs parseAppArgs(const std::vector<std::wstring>& args) {
    AppArgs a;
    for(std::size_t i = 0; i < args.size(); ++i) {
        const auto& x = args[i];
        if(x == L"--selftest") a.selftest = true;
        else if(x == L"--tray") a.tray = true;
        else if(x == L"--hold-ms" && i + 1 < args.size()) { a.holdMs = _wtoi(args[++i].c_str()); if(a.holdMs < 0 || a.holdMs > 60000) a.error = "bad --hold-ms"; }
        else { a.error = "unknown option " + U(x); break; }
    }
    return a;
}

bool AppWindow::create(HINSTANCE inst, bool hidden) {
    g.inst = inst;
    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_STANDARD_CLASSES}; InitCommonControlsEx(&icc);
    WNDCLASSEXW wc{sizeof wc}; wc.lpfnWndProc = mainProc; wc.hInstance = inst; wc.lpszClassName = kMainClass;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW); wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION); wc.hIconSm = wc.hIcon;
    if(!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    WNDCLASSEXW lc{sizeof lc}; lc.lpfnWndProc = loginProc; lc.hInstance = inst; lc.lpszClassName = kLoginClass;
    lc.hCursor = wc.hCursor; lc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1); lc.hIcon = wc.hIcon;
    if(!RegisterClassExW(&lc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    g.wnd = CreateWindowExW(0, kMainClass, L"Veyra PSN 중계", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                            CW_USEDEFAULT, CW_USEDEFAULT, dpi(560), dpi(520), nullptr, nullptr, inst, nullptr);
    if(!g.wnd) return false;
    g.font = CreateFontW(-dpi(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Malgun Gothic");
    g.bigFont = CreateFontW(-dpi(22), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Malgun Gothic");
    g.head = ctl(L"STATIC", L"꺼짐", SS_LEFT, 16, 12, 510, 32, ID_HEAD, g.bigFont);
    g.detail = ctl(L"STATIC", L"", SS_LEFT, 16, 46, 510, 40, ID_DETAIL, g.font);
    g.toggle = ctl(L"BUTTON", L"자동 연결 켜기", BS_PUSHBUTTON, 16, 94, 170, 40, ID_TOGGLE, g.font);
    g.prep = ctl(L"BUTTON", L"지금 연결 준비", BS_PUSHBUTTON, 192, 94, 170, 40, ID_PREP, g.font);
    g.endSess = ctl(L"BUTTON", L"세션 끊기", BS_PUSHBUTTON, 368, 94, 158, 40, ID_ENDSESS, g.font);
    g.account = ctl(L"STATIC", L"", SS_LEFT, 16, 144, 350, 20, ID_ACCOUNT, g.font);
    g.loginBtn = ctl(L"BUTTON", L"PSN 로그인", BS_PUSHBUTTON, 376, 140, 150, 26, ID_LOGIN, g.font);
    ctl(L"STATIC", L"콘솔", SS_LEFT, 16, 174, 50, 22, 0, g.font);
    g.console = ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 70, 170, 456, 200, ID_CONSOLE, g.font);
    g.runLogin = ctl(L"BUTTON", L"Windows를 켜면 트레이로 시작", BS_AUTOCHECKBOX, 16, 206, 260, 22, ID_RUNLOGIN, g.font);
    g.autoStart = ctl(L"BUTTON", L"앱을 열면 자동 연결 켜기", BS_AUTOCHECKBOX, 286, 206, 240, 22, ID_AUTOSTART, g.font);
    ctl(L"STATIC", L"Veyra에서 PS5(127.0.0.1)를 깨우거나 연결하면 통로가 자동으로 열립니다.", SS_LEFT, 16, 236, 510, 20, 0, g.font);
    g.log = ctl(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOINTEGRALHEIGHT | LBS_NOSEL, 16, 262, 510, 200, ID_LOG, g.font);
    // 설정
    g.settings = AppSettings::load(appDir() / "settings.json");
    SendMessageW(g.runLogin, BM_SETCHECK, g.settings.runAtLogin ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g.autoStart, BM_SETCHECK, g.settings.autoStart ? BST_CHECKED : BST_UNCHECKED, 0);
    fillConsoles();
    // 중계 제어: 작업 스레드의 줄을 UI 스레드로 넘긴다
    HWND w = g.wnd;
    g.relay = std::make_unique<RelayController>([w](const std::string& line, const StatusView&) {
        PostMessageW(w, WM_RELAY_LINE, 0, reinterpret_cast<LPARAM>(new std::string(line)));
    });
    // 트레이
    g.tray.cbSize = sizeof g.tray; g.tray.hWnd = g.wnd; g.tray.uID = 1;
    g.tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP; g.tray.uCallbackMessage = WM_TRAY; g.tray.hIcon = wc.hIcon;
    wcscpy_s(g.tray.szTip, L"Veyra PSN 중계 — 꺼짐");
    g.trayAdded = Shell_NotifyIconW(NIM_ADD, &g.tray) != FALSE;
    refreshStatus(); refreshAccount();
    if(!hidden) { ShowWindow(g.wnd, SW_SHOW); UpdateWindow(g.wnd); }
    return true;
}

int AppWindow::loop() {
    MSG msg;
    while(GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return int(msg.wParam);
}

int AppWindow::run(HINSTANCE inst, const std::vector<std::wstring>& args) {
    auto a = parseAppArgs(args);
    if(!a.error.empty()) {
        appOut("error=" + a.error);
        if(!a.selftest) MessageBoxW(nullptr, W("알 수 없는 옵션입니다: " + a.error).c_str(), L"Veyra PSN 중계", MB_ICONERROR);
        return 2;
    }
    HANDLE mtx = CreateMutexW(nullptr, TRUE, kMutexName);
    if(GetLastError() == ERROR_ALREADY_EXISTS) {
        if(HWND other = FindWindowW(kMainClass, nullptr)) PostMessageW(other, WM_SHOW_ME, 0, 0);
        appOut("selftest=second-instance");
        if(mtx) CloseHandle(mtx);
        return 3;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SetProcessDPIAware();
    AppWindow win;
    int rc = 0;
    if(a.selftest) {
        // 창·트레이·WebView2 런타임·설정 경로를 점검하고 끝낸다
        bool made = win.create(inst, true);
        LPWSTR ver = nullptr;
        bool wv = SUCCEEDED(GetAvailableCoreWebView2BrowserVersionString(nullptr, &ver)) && ver;
        std::string verS = ver ? U(ver) : std::string(); if(ver) CoTaskMemFree(ver);
        bool shell = FindWindowW(L"Shell_TrayWnd", nullptr) != nullptr; // 서비스 세션(0)에는 작업 표시줄이 없다
        bool trayOk = g.trayAdded || !shell;
        bool ok = made && wv && trayOk && g.relay != nullptr;
        appOut(std::string("selftest=") + (ok ? "ok" : "bad") + " window=" + (made ? "1" : "0") + " tray=" + (g.trayAdded ? "1" : (shell ? "0" : "noshell")) +
               " webview2=" + (wv ? verS : std::string("missing")) + " login=" + (haveSavedLogin(g.tokenFile()) ? "1" : "0"));
        if(a.holdMs > 0) Sleep(DWORD(a.holdMs));
        g.quitting = true;
        if(g.wnd) DestroyWindow(g.wnd);
        MSG msg; while(PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        rc = ok ? 0 : 2;
    } else {
        if(!win.create(inst, a.tray)) { MessageBoxW(nullptr, L"창을 만들지 못했습니다.", L"Veyra PSN 중계", MB_ICONERROR); rc = 2; }
        else {
            loadConsolesAsync();
            if(g.settings.autoStart && haveSavedLogin(g.tokenFile())) startRelay();
            rc = win.loop();
        }
    }
    g.relay.reset();
    CoUninitialize();
    if(mtx) { ReleaseMutex(mtx); CloseHandle(mtx); }
    return rc;
}
}
