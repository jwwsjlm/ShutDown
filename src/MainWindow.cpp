#include "MainWindow.h"

#include "SettingsStore.h"
#include "ShutdownExecutor.h"
#include "../resources/resource.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <iterator>
#include <memory>

#ifdef _MSC_VER
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "dwmapi.lib")
#endif

namespace {
enum : int {
    IDC_DATE = 1001, IDC_TIME, IDC_HOURS, IDC_MINUTES, IDC_SECONDS, IDC_FORCE, IDC_FALLBACK,
    IDC_AT, IDC_COUNTDOWN, IDC_PAUSE, IDC_CANCEL, IDC_NOW, IDC_CHECK, IDC_GITHUB, IDC_TAB,
    IDC_STATUS, IDC_REMAINING, IDC_DIVIDER, IDC_FORCE_HINT, IDC_FALLBACK_HINT,
    ID_TRAY_SHOW = 2001, ID_TRAY_CANCEL, ID_TRAY_CHECK,
    ID_TRAY_NOW, ID_TRAY_EXIT
};
constexpr UINT WM_TRAY = WM_APP + 10;
constexpr UINT WM_UI_EVENT = WM_APP + 11;
constexpr wchar_t kProjectUrl[] = L"https://github.com/jwwsjlm/ShutDown";
constexpr wchar_t kLatestReleaseUrl[] = L"https://github.com/jwwsjlm/ShutDown/releases/latest";
// Win10 1903 之前头文件里没有这个枚举值，直接写字面量，旧系统上调用只会返回错误码。
constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr int kClientWidth = 528;
constexpr int kClientHeight = 300;
constexpr wchar_t kEmptyDuration[] = L"--:--:--";
constexpr const wchar_t *kTabs[] = {L"关机计划", L"设置"};
constexpr int kTabCount = static_cast<int>(std::size(kTabs));
constexpr COLORREF kDarkBg = RGB(32, 32, 32);
constexpr COLORREF kDarkEditBg = RGB(43, 43, 43);
constexpr COLORREF kDarkText = RGB(230, 230, 230);
constexpr COLORREF kDarkAccent = RGB(76, 194, 255);
constexpr COLORREF kLightLink = RGB(0, 102, 204);
constexpr COLORREF dividerColor(bool dark) { return dark ? RGB(68, 68, 68) : RGB(210, 210, 210); }

void setFont(HWND hwnd, HFONT font) { SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE); }

bool isChecked(HWND hwnd) { return SendMessageW(hwnd, BM_GETCHECK, 0, 0) == BST_CHECKED; }

void applyDarkPickerColors(HPAINTBUFFER buffer, const RECT &rect) {
    RGBQUAD *pixels = nullptr;
    int stride = 0;
    if (FAILED(::GetBufferedPaintBits(buffer, &pixels, &stride))) return;
    ::GdiFlush();
    const COLORREF highlight = ::GetSysColor(COLOR_HIGHLIGHT);
    constexpr int text = GetRValue(kDarkText), background = GetRValue(kDarkEditBg);
    for (int y = 0; y < rect.bottom; ++y) {
        for (int x = 0; x < rect.right; ++x) {
            auto &pixel = pixels[y * stride + x];
            if (RGB(pixel.rgbRed, pixel.rgbGreen, pixel.rgbBlue) == highlight) {
                pixel = {GetBValue(kDarkAccent), GetGValue(kDarkAccent), GetRValue(kDarkAccent), 0};
            } else {
                const int gray = (pixel.rgbRed + 2 * pixel.rgbGreen + pixel.rgbBlue) / 4;
                const BYTE tone = static_cast<BYTE>(text - gray * (text - background) / 255);
                pixel = {tone, tone, tone, 0};
            }
        }
    }
}

// 系统日期控件不采用编辑框的背景色。让它先绘制本地日期格式和当前选区，再映射到深色配色。
LRESULT CALLBACK darkPickerProc(HWND picker, UINT msg, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR) {
    if (msg == WM_ERASEBKGND) return TRUE;
    if (msg != WM_PAINT && msg != WM_PRINTCLIENT)
        return ::DefSubclassProc(picker, msg, wparam, lparam);

    PAINTSTRUCT paint{};
    HDC target = msg == WM_PAINT ? ::BeginPaint(picker, &paint) : reinterpret_cast<HDC>(wparam);
    RECT rect{};
    ::GetClientRect(picker, &rect);
    HDC dc = nullptr;
    HPAINTBUFFER buffer = ::BeginBufferedPaint(target, &rect, BPBF_TOPDOWNDIB, nullptr, &dc);
    ::DefSubclassProc(picker, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(buffer ? dc : target), PRF_CLIENT);
    if (buffer) {
        applyDarkPickerColors(buffer, rect);
        ::EndBufferedPaint(buffer, TRUE);
    }
    if (msg == WM_PAINT) ::EndPaint(picker, &paint);
    return 0;
}

HICON loadAppIcon(int size) {
    return static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                                         size, size, LR_SHARED));
}

void repaintWindow(HWND hwnd) {
    if (!hwnd) return;
    // 只标记需要重绘，避免 RDW_ERASENOW/RDW_UPDATENOW 在切页时同步递归
    // 触发所有子控件绘制，造成消息重入和控件残影/重叠。
    ::RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

std::wstring utf8ToWide(const std::string &value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0) return std::wstring(value.begin(), value.end());
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size);
    return result;
}

std::wstring updatePromptText(const std::string &version) {
    return L"发现新版本 v" + utf8ToWide(version) + L"。\n\n是否打开 GitHub 下载页面？";
}

void openUrl(HWND owner, const wchar_t *url) {
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", url, nullptr, nullptr, SW_SHOWNORMAL));
    if (result <= 32) {
        ::MessageBoxW(owner, L"无法打开浏览器，请稍后重试。", L"打开链接失败", MB_OK | MB_ICONWARNING);
    }
}

std::time_t pickerDateTime(HWND datePicker, HWND timePicker) {
    SYSTEMTIME st{};
    SYSTEMTIME time{};
    if (DateTime_GetSystemtime(datePicker, &st) != GDT_VALID ||
        DateTime_GetSystemtime(timePicker, &time) != GDT_VALID) return 0;
    // DateTime Picker 返回的是本地时间，不能用 SystemTimeToFileTime 直接转 epoch；
    // 否则会被当成 UTC，东八区会多出约 8 小时。
    std::tm local{};
    local.tm_year = st.wYear - 1900;
    local.tm_mon = st.wMonth - 1;
    local.tm_mday = st.wDay;
    local.tm_hour = time.wHour;
    local.tm_min = time.wMinute;
    local.tm_sec = time.wSecond;
    local.tm_isdst = -1;
    const auto result = std::mktime(&local);
    return result == static_cast<std::time_t>(-1) ? 0 : result;
}

void setPickerDateTime(HWND datePicker, HWND timeEdit, std::time_t target) {
    std::tm local{}; localtime_s(&local, &target);
    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(local.tm_year + 1900);
    st.wMonth = static_cast<WORD>(local.tm_mon + 1);
    st.wDay = static_cast<WORD>(local.tm_mday);
    DateTime_SetSystemtime(datePicker, GDT_VALID, &st);
    SYSTEMTIME time{};
    time.wYear = st.wYear; time.wMonth = st.wMonth; time.wDay = st.wDay;
    time.wHour = static_cast<WORD>(local.tm_hour);
    time.wMinute = static_cast<WORD>(local.tm_min);
    time.wSecond = static_cast<WORD>(local.tm_sec);
    DateTime_SetSystemtime(timeEdit, GDT_VALID, &time);
}
}

MainWindow::MainWindow(std::string version)
    : m_updateManager(version), m_windowTitle(L"定时关机 v" + utf8ToWide(version)) {
    m_scheduler.setStateCallback([this](ShutdownScheduler::State state) {
        auto *event = new UiEvent{};
        event->type = UiEvent::Type::SchedulerState;
        event->schedulerState = state;
        post(event);
    });
    m_scheduler.setRemainingCallback([this](std::int64_t seconds) {
        auto *event = new UiEvent{};
        event->type = UiEvent::Type::SchedulerRemaining;
        event->remainingSeconds = seconds;
        post(event);
    });
    m_scheduler.setErrorCallback([this](const std::wstring &message) {
        auto *event = new UiEvent{};
        event->type = UiEvent::Type::SchedulerError;
        event->text = message;
        post(event);
    });
    UpdateManager::Callbacks callbacks;
    callbacks.updateAvailable = [this](const std::string &version) { auto *event = new UiEvent{}; event->type = UiEvent::Type::UpdateAvailable; event->version = version; post(event); };
    callbacks.noUpdateAvailable = [this] { auto *event = new UiEvent{}; event->type = UiEvent::Type::NoUpdate; post(event); };
    callbacks.checkError = [this](const std::wstring &text) { auto *event = new UiEvent{}; event->type = UiEvent::Type::CheckError; event->text = text; post(event); };
    m_updateManager.setCallbacks(std::move(callbacks));
}

MainWindow::~MainWindow() {
    stopSchedulerWorker();
    destroyTray();
    if (m_font) DeleteObject(m_font);
    if (m_fontLarge) DeleteObject(m_fontLarge);
    if (m_linkFont) DeleteObject(m_linkFont);
    if (m_bgBrush) DeleteObject(m_bgBrush);
    if (m_editBrush) DeleteObject(m_editBrush);
}

void MainWindow::PreRegisterClass(WNDCLASS &wc) {
    wc.lpszClassName = L"ShutDown.Win32xx.MainWindow";
    wc.hIcon = loadAppIcon(32);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
}

void MainWindow::PreCreate(CREATESTRUCT &cs) {
    // Win32++ removes WS_VISIBLE before CreateWindowEx and restores it only
    // when it is present in CREATESTRUCT. Without it the first launch stayed
    // hidden in the tray.
    cs.style = WS_VISIBLE | WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    cs.x = CW_USEDEFAULT; cs.y = CW_USEDEFAULT; cs.cx = kClientWidth; cs.cy = kClientHeight;
    cs.lpszName = m_windowTitle.c_str();
}

HWND MainWindow::CreateMain() {
    const HWND hwnd = Create();
    if (hwnd) {
        ::ShowWindow(hwnd, SW_SHOWNORMAL);
        ::UpdateWindow(hwnd);
    }
    return hwnd;
}

int MainWindow::OnCreate(CREATESTRUCT &) {
    ::BufferedPaintInit();
    SendMessageW(GetHwnd(), WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(loadAppIcon(32)));
    SendMessageW(GetHwnd(), WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(loadAppIcon(16)));
    m_dpi = Win32xx::GetWindowDpi(GetHwnd());
    if (m_dpi <= 0) m_dpi = USER_DEFAULT_SCREEN_DPI;
    createControls(); applyTheme(); resizeToContent();
    createTray(); restorePersistedTask();
    startSchedulerWorker();
    return 0;
}

int MainWindow::scale(int value) const { return ::MulDiv(value, m_dpi, 96); }

void MainWindow::resizeToContent() {
    RECT rect{0, 0, scale(kClientWidth), scale(kClientHeight)};
    ::AdjustWindowRect(&rect, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    ::SetWindowPos(GetHwnd(), nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top, SWP_NOMOVE | SWP_NOZORDER);
}

bool MainWindow::systemPrefersDark() {
    DWORD value = 1, size = sizeof(value);
    HKEY key = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        0, KEY_READ, &key) != ERROR_SUCCESS)
        return false;
    const bool light = ::RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, nullptr,
                                          reinterpret_cast<LPBYTE>(&value), &size) == ERROR_SUCCESS && value != 0;
    ::RegCloseKey(key);
    return !light;
}

void MainWindow::applyTheme() {
    m_dark = systemPrefersDark();
    if (m_bgBrush) ::DeleteObject(m_bgBrush);
    if (m_editBrush) ::DeleteObject(m_editBrush);
    m_bgBrush = ::CreateSolidBrush(m_dark ? kDarkBg : ::GetSysColor(COLOR_BTNFACE));
    m_editBrush = ::CreateSolidBrush(kDarkEditBg);
    const wchar_t *theme = m_dark ? L"DarkMode_Explorer" : L"Explorer";
    if (m_tab) ::SetWindowTheme(m_tab, theme, nullptr);
    for (HWND child : m_mainControls) if (child) ::SetWindowTheme(child, theme, nullptr);
    for (HWND child : m_settingsControls) if (child) ::SetWindowTheme(child, theme, nullptr);
    for (HWND picker : {m_dateEdit, m_timeEdit}) {
        if (m_dark) ::SetWindowSubclass(picker, darkPickerProc, 0, 0);
        else ::RemoveWindowSubclass(picker, darkPickerProc, 0);
    }
    DATETIMEPICKERINFO info{};
    info.cbSize = sizeof(info);
    DateTime_GetDateTimePickerInfo(m_timeEdit, &info);
    if (info.hwndUD) ::SetWindowTheme(info.hwndUD, theme, nullptr);
    // Win10 1903 以下该属性不受支持，调用失败即可，保持浅色标题栏。
    const BOOL dark = m_dark ? TRUE : FALSE;
    ::DwmSetWindowAttribute(GetHwnd(), kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark));
    repaintWindow(GetHwnd());
}

void MainWindow::recreateControlsForDpi(int dpi) {
    // 跨显示器拖动时 DPI 变化，绝对布局只能销毁重建；先保留用户已输入的内容。
    const bool force = isChecked(m_force), fallback = isChecked(m_fallback);
    const std::wstring hours = text(m_hours), minutes = text(m_minutes), seconds = text(m_seconds);
    const auto pickedTarget = pickerDateTime(m_dateEdit, m_timeEdit);
    const bool settingsPage = m_tab && TabCtrl_GetCurSel(m_tab) == 1;
    HWND focus = ::GetFocus();
    HWND focusRoot = focus;
    while (focusRoot && ::GetParent(focusRoot) != GetHwnd()) focusRoot = ::GetParent(focusRoot);
    const int focusId = focusRoot ? ::GetDlgCtrlID(focusRoot) : 0;
    DWORD hoursStart = 0, hoursEnd = 0, minutesStart = 0, minutesEnd = 0, secondsStart = 0, secondsEnd = 0;
    if (m_hours) SendMessageW(m_hours, EM_GETSEL, reinterpret_cast<WPARAM>(&hoursStart), reinterpret_cast<LPARAM>(&hoursEnd));
    if (m_minutes) SendMessageW(m_minutes, EM_GETSEL, reinterpret_cast<WPARAM>(&minutesStart), reinterpret_cast<LPARAM>(&minutesEnd));
    if (m_seconds) SendMessageW(m_seconds, EM_GETSEL, reinterpret_cast<WPARAM>(&secondsStart), reinterpret_cast<LPARAM>(&secondsEnd));
    for (HWND child : m_mainControls) if (child) ::DestroyWindow(child);
    for (HWND child : m_settingsControls) if (child) ::DestroyWindow(child);
    if (m_tab) ::DestroyWindow(m_tab);
    m_mainControls.clear(); m_settingsControls.clear(); m_tab = nullptr;
    m_dpi = dpi > 0 ? dpi : m_dpi;
    createControls(); applyTheme();
    if (settingsPage) setSettingsVisible(true);
    SendMessageW(m_force, BM_SETCHECK, force ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(m_fallback, BM_SETCHECK, fallback ? BST_CHECKED : BST_UNCHECKED, 0);
    ::SetWindowTextW(m_hours, hours.c_str());
    ::SetWindowTextW(m_minutes, minutes.c_str());
    ::SetWindowTextW(m_seconds, seconds.c_str());
    SendMessageW(m_hours, EM_SETSEL, hoursStart, hoursEnd);
    SendMessageW(m_minutes, EM_SETSEL, minutesStart, minutesEnd);
    SendMessageW(m_seconds, EM_SETSEL, secondsStart, secondsEnd);
    if (pickedTarget > 0) setPickerDateTime(m_dateEdit, m_timeEdit, pickedTarget);
    ShutdownScheduler::State state;
    std::int64_t remaining = 0;
    {
        std::lock_guard<std::mutex> lock(m_schedulerMutex);
        state = m_scheduler.state();
        remaining = m_scheduler.remainingSeconds();
    }
    updateState(state);
    updateRemaining(remaining);
    refreshUpdateButton();
    if (focusId != 0) {
        HWND restoredFocus = ::GetDlgItem(GetHwnd(), focusId);
        if (restoredFocus && ::IsWindowVisible(restoredFocus) && ::IsWindowEnabled(restoredFocus)) ::SetFocus(restoredFocus);
    }
}

void MainWindow::createControls() {
    m_hasDisplayedState = false;
    m_lastRemainingText.clear();
    m_settingsVisible = false;
    if (m_font) { ::DeleteObject(m_font); m_font = nullptr; }
    if (m_fontLarge) { ::DeleteObject(m_fontLarge); m_fontLarge = nullptr; }
    if (m_linkFont) { ::DeleteObject(m_linkFont); m_linkFont = nullptr; }
    const int fontHeight = scale(14), largeFontHeight = scale(30);
    m_font = CreateFontW(-fontHeight, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    m_fontLarge = CreateFontW(-largeFontHeight, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    LOGFONTW linkLogFont{};
    if (m_font && ::GetObjectW(m_font, sizeof(linkLogFont), &linkLogFont) == sizeof(linkLogFont)) {
        linkLogFont.lfUnderline = TRUE;
        m_linkFont = ::CreateFontIndirectW(&linkLogFont);
    }

    auto control = [this](LPCWSTR cls, LPCWSTR title, DWORD style, int x, int y, int w, int h, int id = 0, DWORD exStyle = 0) {
        return ::CreateWindowExW(exStyle, cls, title, WS_CHILD | style, scale(x), scale(y), scale(w), scale(h),
                                 GetHwnd(), reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    };
    constexpr int left = 24, right = kClientWidth - left;
    constexpr int input = left + 80, buttonWidth = 120, action = right - buttonWidth;
    constexpr int minutes = input + 92, seconds = minutes + 92;
    constexpr int atRow = 64, countRow = 116, statusRow = 186, footer = 244;
    constexpr DWORD label = WS_VISIBLE | SS_CENTERIMAGE;
    constexpr DWORD field = WS_VISIBLE | WS_TABSTOP;
    constexpr DWORD button = field | BS_PUSHBUTTON;
    constexpr DWORD number = field | ES_NUMBER | ES_CENTER;

    m_tab = control(WC_TABCONTROLW, L"", field | TCS_FIXEDWIDTH, left, 10, right - left, 36, IDC_TAB);
    setFont(m_tab, m_font);
    TabCtrl_SetItemSize(m_tab, scale((right - left) / kTabCount - 2), scale(36));
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    for (int i = 0; i < kTabCount; ++i) {
        item.pszText = const_cast<LPWSTR>(kTabs[i]);
        TabCtrl_InsertItem(m_tab, i, &item);
    }
    ::SetWindowSubclass(m_tab, tabProc, 0, reinterpret_cast<DWORD_PTR>(this));

    auto *labelAt = control(L"STATIC", L"指定时间", label, left, atRow, 72, 34);
    m_dateEdit = control(DATETIMEPICK_CLASSW, L"", field | DTS_SHORTDATECENTURYFORMAT, input, atRow + 3, 144, 28, IDC_DATE);
    m_timeEdit = control(DATETIMEPICK_CLASSW, L"", field | DTS_TIMEFORMAT | DTS_UPDOWN, input + 156, atRow + 3, 104, 28, IDC_TIME);
    DateTime_SetFormat(m_timeEdit, L"HH:mm:ss");
    setPickerDateTime(m_dateEdit, m_timeEdit, std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()) + 3600);
    auto *atButton = control(L"BUTTON", L"设置定时关机", button, action, atRow, buttonWidth, 34, IDC_AT);

    auto *countLabel = control(L"STATIC", L"倒计时长", label, left, countRow, 72, 34);
    m_hours = control(L"EDIT", L"0", number, input, countRow + 4, 52, 26, IDC_HOURS, WS_EX_CLIENTEDGE);
    m_minutes = control(L"EDIT", L"0", number, minutes, countRow + 4, 52, 26, IDC_MINUTES, WS_EX_CLIENTEDGE);
    m_seconds = control(L"EDIT", L"0", number, seconds, countRow + 4, 52, 26, IDC_SECONDS, WS_EX_CLIENTEDGE);
    auto *hoursLabel = control(L"STATIC", L"时", label, input + 60, countRow, 20, 34);
    auto *minutesLabel = control(L"STATIC", L"分", label, minutes + 60, countRow, 20, 34);
    auto *secondsLabel = control(L"STATIC", L"秒", label, seconds + 60, countRow, 20, 34);
    auto *countButton = control(L"BUTTON", L"开始倒计时", button, action, countRow, buttonWidth, 34, IDC_COUNTDOWN);

    auto *divider = control(L"STATIC", L"", WS_VISIBLE, left, 172, right - left, 1, IDC_DIVIDER);
    auto *remainingLabel = control(L"STATIC", L"剩余时间", label, left, statusRow, 72, 44);
    m_remaining = control(L"STATIC", kEmptyDuration, label, input, statusRow, 260, 44, IDC_REMAINING);
    auto *statusLabel = control(L"STATIC", L"任务状态", label, action, statusRow, 60, 44);
    m_status = control(L"STATIC", L"空闲", label | SS_RIGHT, action + 60, statusRow, 60, 44, IDC_STATUS);
    m_pause = control(L"BUTTON", L"暂停", button | WS_DISABLED, left, footer, buttonWidth, 34, IDC_PAUSE);
    auto *cancelButton = control(L"BUTTON", L"取消任务", button, left + buttonWidth + 12, footer, buttonWidth, 34, IDC_CANCEL);
    auto *nowButton = control(L"BUTTON", L"立即关机", button, action, footer, buttonWidth, 34, IDC_NOW);

    constexpr DWORD option = WS_TABSTOP | BS_AUTOCHECKBOX;
    m_force = control(L"BUTTON", L"强制关闭应用", option, left, 64, 240, 26, IDC_FORCE);
    auto *forceHint = control(L"STATIC", L"应用中未保存的数据可能会丢失。", SS_CENTERIMAGE, left + 20, 92, 450, 24, IDC_FORCE_HINT);
    m_fallback = control(L"BUTTON", L"同时创建 Windows 计划任务", option, left, 136, 300, 26, IDC_FALLBACK);
    auto *fallbackHint = control(L"STATIC", L"如果程序意外退出，Windows 仍可按计划关机。", SS_CENTERIMAGE, left + 20, 164, 450, 24, IDC_FALLBACK_HINT);
    auto *settingsDivider = control(L"STATIC", L"", 0, left, 220, right - left, 1, IDC_DIVIDER);
    auto *version = control(L"STATIC", m_windowTitle.c_str(), SS_CENTERIMAGE, left, footer, 160, 34);
    m_githubLink = control(L"STATIC", L"GitHub 项目主页", WS_TABSTOP | SS_NOTIFY | SS_CENTERIMAGE | SS_CENTER,
                           (kClientWidth - buttonWidth) / 2, footer, buttonWidth, 34, IDC_GITHUB);
    m_checkUpdate = control(L"BUTTON", L"检查更新", WS_TABSTOP | BS_PUSHBUTTON, action, footer, buttonWidth, 34, IDC_CHECK);

    m_mainControls = {labelAt, m_dateEdit, m_timeEdit, atButton, countLabel, m_hours, m_minutes, m_seconds,
                      hoursLabel, minutesLabel, secondsLabel, countButton, divider, remainingLabel, m_remaining,
                      statusLabel, m_status, m_pause, cancelButton, nowButton};
    m_settingsControls = {m_force, forceHint, m_fallback, fallbackHint, settingsDivider, version, m_githubLink, m_checkUpdate};
    for (HWND child : m_mainControls) setFont(child, m_font);
    for (HWND child : m_settingsControls) setFont(child, m_font);
    setFont(m_githubLink, m_linkFont ? m_linkFont : m_font);
    setFont(m_remaining, m_fontLarge);
    refreshUpdateButton();
}

// 只绘制页签标题，键盘导航、切页和辅助功能仍由系统 Tab 控件处理。
LRESULT CALLBACK MainWindow::tabProc(HWND tab, UINT msg, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR data) {
    const auto *window = reinterpret_cast<const MainWindow *>(data);
    if (msg == WM_ERASEBKGND) return TRUE;
    if (!window->m_bgBrush || (msg != WM_PAINT && msg != WM_PRINTCLIENT && msg != WM_PRINT))
        return ::DefSubclassProc(tab, msg, wparam, lparam);

    PAINTSTRUCT paint{};
    HDC dc = msg == WM_PAINT ? ::BeginPaint(tab, &paint) : reinterpret_cast<HDC>(wparam);
    const int saved = ::SaveDC(dc);
    RECT client{};
    ::GetClientRect(tab, &client);
    ::FillRect(dc, &client, window->m_bgBrush);
    ::SelectObject(dc, window->m_font);
    ::SetBkMode(dc, TRANSPARENT);
    const COLORREF accent = window->m_dark ? kDarkAccent : kLightLink;
    const COLORREF textColor = window->m_dark ? kDarkText : ::GetSysColor(COLOR_WINDOWTEXT);
    const int selected = TabCtrl_GetCurSel(tab);
    for (int i = 0; i < kTabCount; ++i) {
        const bool active = i == selected;
        RECT rect{client.right * i / kTabCount, 0, client.right * (i + 1) / kTabCount, client.bottom};
        ::SetTextColor(dc, active ? accent : textColor);
        ::DrawTextW(dc, kTabs[i], -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (active && ::GetFocus() == tab && !(::SendMessageW(tab, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS))
            ::DrawFocusRect(dc, &rect);
        rect.top = rect.bottom - window->scale(active ? 2 : 1);
        ::SetDCBrushColor(dc, active ? accent : dividerColor(window->m_dark));
        ::FillRect(dc, &rect, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
    }
    ::RestoreDC(dc, saved);
    if (msg == WM_PAINT) ::EndPaint(tab, &paint);
    return 0;
}

void MainWindow::setSettingsVisible(bool visible) {
    if (m_settingsVisible == visible) return;
    m_settingsVisible = visible;
    if (m_tab) TabCtrl_SetCurSel(m_tab, visible ? 1 : 0);
    for (HWND hwnd : m_mainControls) if (hwnd) ::ShowWindow(hwnd, visible ? SW_HIDE : SW_SHOW);
    for (HWND hwnd : m_settingsControls) if (hwnd) ::ShowWindow(hwnd, visible ? SW_SHOW : SW_HIDE);
    // 切页只提交一次异步重绘，避免同步递归刷新导致控件重叠。
    repaintWindow(GetHwnd());
}

void MainWindow::createTray() {
    m_tray = NOTIFYICONDATAW{}; m_tray.cbSize = sizeof(NOTIFYICONDATAW); m_tray.hWnd = GetHwnd(); m_tray.uID = 1; m_tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP; m_tray.uCallbackMessage = WM_TRAY; m_tray.hIcon = loadAppIcon(16); wcscpy_s(m_tray.szTip, L"定时关机");
    m_trayCreated = Shell_NotifyIconW(NIM_ADD, &m_tray) == TRUE;
    m_lastTrayTip = m_trayCreated ? L"定时关机" : L"";
    updateTrayTip();
}

void MainWindow::destroyTray() { if (m_trayCreated) Shell_NotifyIconW(NIM_DELETE, &m_tray); m_trayCreated = false; m_lastTrayTip.clear(); }

void MainWindow::restorePersistedTask() {
    const auto task = SettingsStore::loadTask();
    if (task.type == PersistedTask::Type::None) return;
    if (::MessageBoxW(GetHwnd(), L"检测到上次未完成的关机任务，是否恢复？", L"恢复任务", MB_YESNO | MB_ICONQUESTION) == IDYES) {
        std::wstring error;
        bool restored = false;
        {
            std::lock_guard<std::mutex> lock(m_schedulerMutex);
            restored = m_scheduler.restore(task, &error);
        }
        if (restored) wakeSchedulerWorker();
        if (!restored && !error.empty()) ::MessageBoxW(GetHwnd(), error.c_str(), L"恢复失败", MB_OK | MB_ICONWARNING);
    } else SettingsStore::clearTask();
}

void MainWindow::setText(HWND controlHandle, const std::wstring &value) { ::SetWindowTextW(controlHandle, value.c_str()); }
std::wstring MainWindow::text(HWND controlHandle) const { wchar_t buffer[512]{}; ::GetWindowTextW(controlHandle, buffer, 512); return buffer; }

void MainWindow::scheduleAt() {
    std::wstring error;
    const auto target = pickerDateTime(m_dateEdit, m_timeEdit);
    bool scheduled = false;
    {
        std::lock_guard<std::mutex> lock(m_schedulerMutex);
        scheduled = m_scheduler.scheduleAt(target, isChecked(m_force), isChecked(m_fallback), &error);
    }
    wakeSchedulerWorker();
    if (!scheduled) ::MessageBoxW(GetHwnd(), error.c_str(), L"设置失败", MB_OK | MB_ICONWARNING);
}

void MainWindow::scheduleCountdown() {
    const auto h = _wtoi(text(m_hours).c_str()), m = _wtoi(text(m_minutes).c_str()), s = _wtoi(text(m_seconds).c_str());
    const std::int64_t seconds = static_cast<std::int64_t>(h) * 3600 + m * 60 + s;
    if (seconds <= 0) {
        ::MessageBoxW(GetHwnd(), L"倒计时必须大于 0 秒。", L"设置失败", MB_OK | MB_ICONWARNING);
        return;
    }
    if (seconds <= 10 * 60) {
        const int answer = ::MessageBoxW(
            GetHwnd(),
            L"当前倒计时距离关机只有 10 分钟以内，确认输入的日期/倒计时无误吗？",
            L"确认定时关机",
            MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
        if (answer != IDYES) return;
    }
    std::wstring error;
    bool scheduled = false;
    {
        std::lock_guard<std::mutex> lock(m_schedulerMutex);
        scheduled = m_scheduler.scheduleCountdown(seconds, isChecked(m_force), isChecked(m_fallback), &error);
    }
    wakeSchedulerWorker();
    if (!scheduled) {
        ::MessageBoxW(GetHwnd(), error.c_str(), L"设置失败", MB_OK | MB_ICONWARNING);
        return;
    }
    // 倒计时启动后，把预计关机时刻同步显示到日期选择框和时间框，方便核对。
    const auto target = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()) + seconds;
    setPickerDateTime(m_dateEdit, m_timeEdit, target);
}

void MainWindow::cancelTask() {
    {
        std::lock_guard<std::mutex> lock(m_schedulerMutex);
        m_scheduler.cancel();
    }
    wakeSchedulerWorker();
}

void MainWindow::togglePause() {
    {
        std::lock_guard<std::mutex> lock(m_schedulerMutex);
        if (m_scheduler.state() == ShutdownScheduler::State::Paused) m_scheduler.resume();
        else m_scheduler.pause();
    }
    wakeSchedulerWorker();
}

void MainWindow::executeNow() {
    if (::MessageBoxW(GetHwnd(), L"立即关机？", L"确认关机", MB_YESNO | MB_ICONWARNING) != IDYES) return;
    {
        std::lock_guard<std::mutex> lock(m_schedulerMutex);
        m_scheduler.cancel();
    }
    wakeSchedulerWorker();
    std::wstring error;
    if (!ShutdownExecutor::execute(isChecked(m_force), &error)) ::MessageBoxW(GetHwnd(), error.c_str(), L"关机失败", MB_OK | MB_ICONERROR);
}

void MainWindow::checkForUpdates() {
    if (m_updateCheckInProgress) return;
    m_updateCheckInProgress = true;
    refreshUpdateButton();
    m_updateManager.checkForUpdates();
}

void MainWindow::refreshUpdateButton() {
    if (!m_checkUpdate) return;
    ::EnableWindow(m_checkUpdate, m_updateCheckInProgress ? FALSE : TRUE);
    setText(m_checkUpdate, m_updateCheckInProgress ? L"检查中..." : L"检查更新");
}

std::wstring MainWindow::formatDuration(std::int64_t seconds) {
    wchar_t buffer[64]{}; swprintf_s(buffer, 64, L"%02lld:%02lld:%02lld", seconds / 3600, (seconds / 60) % 60, seconds % 60); return buffer;
}

void MainWindow::updateRemaining(std::int64_t seconds) {
    const std::wstring value = seconds > 0 ? formatDuration(seconds) : kEmptyDuration;
    if (value != m_lastRemainingText) {
        setText(m_remaining, value);
        m_lastRemainingText = value;
    }
    // 托盘只在状态变化、用户显示窗口或用户打开托盘菜单时更新，不再由界面定时轮询。
    if (!::IsWindowVisible(GetHwnd())) updateTrayTip();
}

void MainWindow::updateState(ShutdownScheduler::State state) {
    if (!m_hasDisplayedState || state != m_displayedState) {
        const wchar_t *label = L"空闲"; if (state == ShutdownScheduler::State::Armed) label = L"已设置"; else if (state == ShutdownScheduler::State::Paused) label = L"已暂停"; else if (state == ShutdownScheduler::State::Executing) label = L"正在关机"; else if (state == ShutdownScheduler::State::Completed) label = L"已完成"; else if (state == ShutdownScheduler::State::Error) label = L"失败";
        const bool active = state == ShutdownScheduler::State::Armed || state == ShutdownScheduler::State::Paused;
        setText(m_status, label); ::EnableWindow(m_pause, active); setText(m_pause, state == ShutdownScheduler::State::Paused ? L"继续" : L"暂停");
        m_displayedState = state;
        m_hasDisplayedState = true;
    }
    updateTrayTip();
}

void MainWindow::startSchedulerWorker() {
    std::lock_guard<std::mutex> lock(m_schedulerWorkerMutex);
    if (m_schedulerWorker.joinable()) return;
    m_schedulerWorkerStop = false;
    m_schedulerWorker = std::thread(&MainWindow::schedulerWorkerLoop, this);
}

void MainWindow::stopSchedulerWorker() {
    {
        std::lock_guard<std::mutex> lock(m_schedulerWorkerMutex);
        m_schedulerWorkerStop = true;
    }
    m_schedulerWorkerCv.notify_all();
    if (m_schedulerWorker.joinable()) m_schedulerWorker.join();
}

void MainWindow::wakeSchedulerWorker() {
    m_schedulerWorkerCv.notify_all();
}

void MainWindow::schedulerWorkerLoop() {
    std::unique_lock<std::mutex> waitLock(m_schedulerWorkerMutex);
    while (!m_schedulerWorkerStop) {
        ShutdownScheduler::State state = ShutdownScheduler::State::Idle;
        std::int64_t remaining = 0;
        {
            std::lock_guard<std::mutex> schedulerLock(m_schedulerMutex);
            state = m_scheduler.state();
            if (state == ShutdownScheduler::State::Armed) remaining = m_scheduler.remainingSeconds();
        }

        if (state != ShutdownScheduler::State::Armed) {
            // 没有活动倒计时时不轮询，只有设置/暂停/继续/取消或销毁窗口时被唤醒。
            m_schedulerWorkerCv.wait(waitLock);
            continue;
        }

        if (remaining <= 0) {
            // 到点执行关机。销毁流程会等待这次执行完成后再 join worker，
            // 因而不会在 ShutdownExecutor 使用期间销毁窗口对象。
            {
                std::lock_guard<std::mutex> schedulerLock(m_schedulerMutex);
                m_scheduler.tick();
            }
            continue;
        }

        // 不使用 HWND/WM_TIMER。后台线程每秒只计算一次剩余值并发送一个
        // 目标控件更新，不触发窗口布局或全窗口重绘；设置、暂停、继续、取消
        // 会通过 condition_variable 立即打断等待并重新读取任务状态。
        const auto waitSeconds = std::min<std::int64_t>(remaining, 1);
        if (m_schedulerWorkerCv.wait_for(waitLock, std::chrono::seconds(waitSeconds)) == std::cv_status::no_timeout)
            continue;
        {
            std::lock_guard<std::mutex> schedulerLock(m_schedulerMutex);
            m_scheduler.tick();
        }
    }
}

std::wstring MainWindow::currentCountdownText() const {
    ShutdownScheduler::State state;
    std::int64_t remaining = 0;
    {
        std::lock_guard<std::mutex> lock(m_schedulerMutex);
        state = m_scheduler.state();
        if (state == ShutdownScheduler::State::Armed || state == ShutdownScheduler::State::Paused)
            remaining = m_scheduler.remainingSeconds();
    }
    if (state != ShutdownScheduler::State::Armed && state != ShutdownScheduler::State::Paused) return L"无活动任务";
    const std::wstring prefix = state == ShutdownScheduler::State::Paused ? L"已暂停: " : L"倒计时: ";
    return prefix + formatDuration(remaining);
}

void MainWindow::updateTrayTip() {
    if (!m_trayCreated) return;
    ShutdownScheduler::State state;
    std::int64_t remaining = 0;
    {
        std::lock_guard<std::mutex> lock(m_schedulerMutex);
        state = m_scheduler.state();
        if (state == ShutdownScheduler::State::Armed || state == ShutdownScheduler::State::Paused)
            remaining = m_scheduler.remainingSeconds();
    }
    std::wstring tip = L"定时关机";
    if (state == ShutdownScheduler::State::Paused) {
        tip += L" - 已暂停: " + formatDuration(remaining);
    } else if (state == ShutdownScheduler::State::Armed) {
        if (::IsWindowVisible(GetHwnd())) {
            tip += L" - 倒计时运行中";
        } else if (remaining > 60) {
            const auto totalMinutes = (remaining + 59) / 60;
            const auto hours = totalMinutes / 60;
            const auto minutes = totalMinutes % 60;
            tip += L" - 约 ";
            if (hours > 0) tip += std::to_wstring(hours) + L" 小时 ";
            tip += std::to_wstring(minutes) + L" 分钟";
        } else {
            tip += L" - 倒计时: " + formatDuration(remaining);
        }
    }
    if (tip == m_lastTrayTip) return;
    wcscpy_s(m_tray.szTip, tip.c_str());
    m_tray.uFlags = NIF_TIP;
    if (Shell_NotifyIconW(NIM_MODIFY, &m_tray)) m_lastTrayTip = tip;
}

void MainWindow::showFromTray() {
    ::ShowWindow(GetHwnd(), SW_SHOWNORMAL);
    std::int64_t remaining = 0;
    {
        std::lock_guard<std::mutex> lock(m_schedulerMutex);
        remaining = m_scheduler.remainingSeconds();
    }
    updateRemaining(remaining);
    updateTrayTip();
    ::SetForegroundWindow(GetHwnd());
}

void MainWindow::post(UiEvent *event) { if (!PostMessageW(GetHwnd(), WM_UI_EVENT, 0, reinterpret_cast<LPARAM>(event))) delete event; }

void MainWindow::handleEvent(std::unique_ptr<UiEvent> event) {
    switch (event->type) {
    case UiEvent::Type::UpdateAvailable:
        m_updateCheckInProgress = false;
        refreshUpdateButton();
        if (::MessageBoxW(GetHwnd(), updatePromptText(event->version).c_str(), L"发现新版本", MB_YESNO | MB_ICONINFORMATION) == IDYES) openUrl(GetHwnd(), kLatestReleaseUrl);
        break;
    case UiEvent::Type::NoUpdate:
        m_updateCheckInProgress = false;
        refreshUpdateButton();
        ::MessageBoxW(GetHwnd(), L"当前已经是最新版本。", L"检查更新", MB_OK | MB_ICONINFORMATION);
        break;
    case UiEvent::Type::CheckError:
        m_updateCheckInProgress = false;
        refreshUpdateButton();
        ::MessageBoxW(GetHwnd(), event->text.c_str(), L"检查更新失败", MB_OK | MB_ICONWARNING);
        break;
    case UiEvent::Type::SchedulerState: {
        // 事件可能在 UI 忙时排队；处理时重新读取最新状态，避免旧消息覆盖新状态。
        ShutdownScheduler::State state;
        {
            std::lock_guard<std::mutex> lock(m_schedulerMutex);
            state = m_scheduler.state();
        }
        updateState(state);
        break;
    }
    case UiEvent::Type::SchedulerRemaining: {
        std::int64_t remaining = 0;
        {
            std::lock_guard<std::mutex> lock(m_schedulerMutex);
            remaining = m_scheduler.remainingSeconds();
        }
        updateRemaining(remaining);
        break;
    }
    case UiEvent::Type::SchedulerError:
        ::MessageBoxW(GetHwnd(), event->text.c_str(), L"关机失败", MB_ICONERROR);
        break;
    }
}

BOOL MainWindow::OnCommand(WPARAM wparam, LPARAM) {
    if (LOWORD(wparam) == IDC_GITHUB && HIWORD(wparam) == STN_CLICKED) {
        openUrl(GetHwnd(), kProjectUrl);
        return TRUE;
    }
    switch (LOWORD(wparam)) { case IDC_AT: scheduleAt(); return TRUE; case IDC_COUNTDOWN: scheduleCountdown(); return TRUE; case IDC_PAUSE: togglePause(); return TRUE; case IDC_CANCEL: cancelTask(); return TRUE; case IDC_NOW: executeNow(); return TRUE; case IDC_CHECK: checkForUpdates(); return TRUE; }
    return FALSE;
}

LRESULT MainWindow::OnNotify(WPARAM wparam, LPARAM lparam) {
    auto *notify = reinterpret_cast<NMHDR *>(lparam);
    if (notify && notify->code == TCN_SELCHANGE &&
        (notify->hwndFrom == m_tab || static_cast<int>(notify->idFrom) == IDC_TAB)) {
        setSettingsVisible(TabCtrl_GetCurSel(m_tab) == 1);
        return TRUE;
    }
    return CWnd::OnNotify(wparam, lparam);
}

bool MainWindow::askCloseWithActiveTask() {
    const int choice = ::MessageBoxW(GetHwnd(), L"当前存在活动任务。退出时保留任务吗？", L"退出程序", MB_YESNOCANCEL | MB_ICONQUESTION);
    if (choice == IDCANCEL) return false;
    if (choice == IDNO) cancelTask();
    return true;
}

void MainWindow::OnClose() {
    bool active = false;
    {
        std::lock_guard<std::mutex> lock(m_schedulerMutex);
        active = m_scheduler.isActive();
    }
    if (!m_forceQuit && active && !askCloseWithActiveTask()) return;
    DestroyWindow(GetHwnd());
}

void MainWindow::OnDestroy() {
    ::BufferedPaintUnInit();
    m_updateCheckInProgress = false;
    stopSchedulerWorker();
    m_updateManager.stopAndJoin();
    MSG message{};
    while (::PeekMessageW(&message, GetHwnd(), WM_UI_EVENT, WM_UI_EVENT, PM_REMOVE)) {
        delete reinterpret_cast<UiEvent *>(message.lParam);
    }
    destroyTray();
    PostQuitMessage(0);
}

LRESULT MainWindow::WndProc(UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_SIZE && wparam == SIZE_MINIMIZED) { ::ShowWindow(GetHwnd(), SW_HIDE); updateTrayTip(); return 0; }
    if (msg == WM_TRAY && m_trayCreated) {
        if (lparam == WM_LBUTTONDBLCLK || lparam == WM_LBUTTONUP) showFromTray();
        if (lparam == WM_RBUTTONUP) {
            POINT point{}; GetCursorPos(&point);
            HMENU menu = CreatePopupMenu();
            const std::wstring countdown = currentCountdownText();
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, countdown.c_str());
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"显示窗口");
            AppendMenuW(menu, MF_STRING, ID_TRAY_CANCEL, L"取消任务");
            AppendMenuW(menu, MF_STRING | (m_updateCheckInProgress ? MF_GRAYED : MF_ENABLED), ID_TRAY_CHECK, L"检查更新");
            AppendMenuW(menu, MF_STRING, ID_TRAY_NOW, L"立即关机");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, L"退出");
            ::SetForegroundWindow(GetHwnd());
            const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, point.x, point.y, 0, GetHwnd(), nullptr);
            DestroyMenu(menu);
            if (cmd == ID_TRAY_SHOW) showFromTray();
            else if (cmd == ID_TRAY_CANCEL) cancelTask();
            else if (cmd == ID_TRAY_CHECK) checkForUpdates();
            else if (cmd == ID_TRAY_NOW) executeNow();
            else if (cmd == ID_TRAY_EXIT) { m_forceQuit = true; DestroyWindow(GetHwnd()); }
        }
        return 0;
    }
    if (msg == WM_DPICHANGED) {
        const auto *suggested = reinterpret_cast<RECT *>(lparam);
        ::SetWindowPos(GetHwnd(), nullptr, suggested->left, suggested->top,
                       suggested->right - suggested->left, suggested->bottom - suggested->top,
                       SWP_NOZORDER | SWP_NOACTIVATE);
        recreateControlsForDpi(LOWORD(wparam));
        return 0;
    }
    if (msg == WM_SETTINGCHANGE && lparam && wcscmp(reinterpret_cast<LPCWSTR>(lparam), L"ImmersiveColorSet") == 0) {
        applyTheme();
        return 0;
    }
    if (msg == WM_ERASEBKGND && m_dark && m_bgBrush) {
        RECT rect{};
        ::GetClientRect(GetHwnd(), &rect);
        ::FillRect(reinterpret_cast<HDC>(wparam), &rect, m_bgBrush);
        return 1;
    }
    if ((msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORBTN) && m_bgBrush) {
        const HDC dc = reinterpret_cast<HDC>(wparam);
        const HWND target = reinterpret_cast<HWND>(lparam);
        ::SetBkMode(dc, TRANSPARENT);
        const int id = ::GetDlgCtrlID(target);
        if (id == IDC_DIVIDER) {
            ::SetDCBrushColor(dc, dividerColor(m_dark));
            return reinterpret_cast<LRESULT>(::GetStockObject(DC_BRUSH));
        }
        if (id == IDC_FORCE_HINT || id == IDC_FALLBACK_HINT) {
            ::SetTextColor(dc, m_dark ? RGB(184, 184, 184) : RGB(90, 90, 90));
        } else if (target == m_githubLink || target == m_remaining) {
            ::SetTextColor(dc, m_dark ? kDarkAccent : kLightLink);
        } else {
            ::SetTextColor(dc, m_dark ? kDarkText : ::GetSysColor(COLOR_WINDOWTEXT));
        }
        return reinterpret_cast<LRESULT>(m_bgBrush);
    }
    if (m_dark && m_editBrush && msg == WM_CTLCOLOREDIT) {
        const HDC dc = reinterpret_cast<HDC>(wparam);
        ::SetBkColor(dc, kDarkEditBg);
        ::SetTextColor(dc, kDarkText);
        return reinterpret_cast<LRESULT>(m_editBrush);
    }
    if (msg == WM_SETCURSOR && reinterpret_cast<HWND>(wparam) == m_githubLink) {
        ::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
    }
    if (msg == WM_UI_EVENT) { handleEvent(std::unique_ptr<UiEvent>(reinterpret_cast<UiEvent *>(lparam))); return 0; }
    return CWnd::WndProc(msg, wparam, lparam);
}
