#include "tauricpp/window.hpp"
#include "tauricpp/bridge.hpp"
#include "tauricpp/virtual_fs.hpp"

#include <WebView2.h>
#include <wrl.h>
#include <shlwapi.h>
#include <shellscalingapi.h>
#include <versionhelpers.h>
#include <ole2.h>
#include <dwmapi.h>
#include <queue>
#include <mutex>

// GET_X_LPARAM/GET_Y_LPARAM 原本位于 windowsx.h，但该头文件把 IsMinimized/IsMaximized
// 定义为宏，会与 Window::IsMinimized()/IsMaximized() 成员函数冲突，因此只取所需宏
#ifndef GET_X_LPARAM
#define GET_X_LPARAM(lp) ((int)(short)LOWORD(lp))
#endif
#ifndef GET_Y_LPARAM
#define GET_Y_LPARAM(lp) ((int)(short)HIWORD(lp))
#endif

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "shcore.lib")   // 用于 GetDpiForMonitor / SetProcessDpiAwarenessContext
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "dwmapi.lib")   // 用于 DwmSetWindowAttribute / DwmExtendFrameIntoClientArea

// 兼容较旧 SDK：DWM 边框颜色属性（Windows 11 build 22000+）
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWA_COLOR_NONE
#define DWMWA_COLOR_NONE 0xFFFFFFFE
#endif
// 兼容较旧 SDK：DWM 圆角偏好属性（Windows 11 build 22000+）
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_DEFAULT
#define DWMWCP_DEFAULT 0
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif

using namespace Microsoft::WRL;

// 自定义窗口消息 - 用于投递JS到UI线程执行
static const UINT WM_TAURICP_EXECUTE_JS = WM_APP + 1;

// ============================================================================
// FileDropTarget - 实现 IDropTarget 接口，拦截文件拖拽
// ============================================================================
class FileDropTarget : public IDropTarget {
public:
    FileDropTarget(HWND hwnd) : hwnd_(hwnd), refCount_(1) {}

    // IUnknown
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refCount_); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG c = InterlockedDecrement(&refCount_);
        if (c == 0) delete this;
        return c;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDropTarget) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }

    // IDropTarget
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* pDataObj, DWORD grfKeyState, POINTL pt, DWORD* pdwEffect) override {
        dataObj_ = pDataObj;
        *pdwEffect = DROPEFFECT_COPY;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD grfKeyState, POINTL pt, DWORD* pdwEffect) override {
        *pdwEffect = DROPEFFECT_COPY;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        dataObj_ = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* pDataObj, DWORD grfKeyState, POINTL pt, DWORD* pdwEffect) override {
        *pdwEffect = DROPEFFECT_NONE;
        // 检查是否包含 CF_HDROP 格式（文件拖拽）
        FORMATETC fmt = { CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM stg;
        if (SUCCEEDED(pDataObj->GetData(&fmt, &stg))) {
            HDROP hDrop = static_cast<HDROP>(GlobalLock(stg.hGlobal));
            if (hDrop) {
                UINT fileCount = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
                if (fileCount > 0) {
                    wchar_t pathW[MAX_PATH] = {};
                    DragQueryFileW(hDrop, 0, pathW, MAX_PATH);
                    // 宽字符转UTF-8
                    int len = WideCharToMultiByte(CP_UTF8, 0, pathW, -1, nullptr, 0, nullptr, nullptr);
                    std::string utf8Path(len, 0);
                    WideCharToMultiByte(CP_UTF8, 0, pathW, -1, &utf8Path[0], len, nullptr, nullptr);
                    if (!utf8Path.empty() && utf8Path.back() == '\0') utf8Path.pop_back();

                    // 获取鼠标坐标（相对于窗口客户区）
                    POINT cursorPos;
                    GetCursorPos(&cursorPos);
                    ScreenToClient(hwnd_, &cursorPos);

                    // 发送事件给前端（包含鼠标X坐标，用于判断左/右）
                    nlohmann::json pathJson;
                    pathJson["path"] = utf8Path;
                    pathJson["x"] = cursorPos.x;
                    pathJson["y"] = cursorPos.y;
                    tauricpp::Bridge::Instance().Emit("file-dropped", pathJson);
                }
                GlobalUnlock(stg.hGlobal);
            }
            ReleaseStgMedium(&stg);
            *pdwEffect = DROPEFFECT_COPY;
        }
        dataObj_ = nullptr;
        return S_OK;
    }

private:
    HWND hwnd_;
    LONG refCount_;
    ComPtr<IDataObject> dataObj_;
};


// ============================================================================
// DPI 辅助：Per-Monitor V2 感知（运行时兜底，即便 manifest 缺失也能正常渲染）
// ============================================================================
static void EnsurePerMonitorDpiAwareV2() {
    // 优先使用 Win10+ 的 PerMonitorV2：系统自动缩放非客户区 + 子窗口 DPI 通知
    typedef BOOL(WINAPI* PSetProcessDpiAwarenessContext)(DPI_AWARENESS_CONTEXT);
    auto setContext = reinterpret_cast<PSetProcessDpiAwarenessContext>(
        ::GetProcAddress(::GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"));
    if (setContext) {
        // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = -4
        if (setContext(reinterpret_cast<DPI_AWARENESS_CONTEXT>(-4))) {
            return;
        }
    }
    // Win8.1 兜底：PROCESS_PER_MONITOR_DPI_AWARE = 2
    typedef HRESULT(WINAPI* PSetProcessDpiAwareness)(PROCESS_DPI_AWARENESS);
    auto setAwareness = reinterpret_cast<PSetProcessDpiAwareness>(
        ::GetProcAddress(::GetModuleHandleW(L"shcore.dll"), "SetProcessDpiAwareness"));
    if (setAwareness) {
        setAwareness(PROCESS_PER_MONITOR_DPI_AWARE);
    }
}

namespace tauricpp {

// ============================================================================
// EventTokens::Impl - 持有WebView2事件注册令牌
// ============================================================================
struct Window::EventTokens::Impl {
    EventRegistrationToken webResourceRequestedToken = {};
    EventRegistrationToken webMessageReceivedToken = {};
    EventRegistrationToken navigationCompletedToken = {};
    EventRegistrationToken sourceChangedToken = {};
    EventRegistrationToken focusChangedToken = {};
};

Window::EventTokens::EventTokens() : impl(std::make_unique<Impl>()) {}
Window::EventTokens::~EventTokens() = default;

// ============================================================================
// 构造/析构
// ============================================================================
Window::Window(const Config& config) : config_(config) {}

Window::~Window() {
    shutting_down_ = true;

    // 清理文件拖拽目标
    if (fileDropTarget_) {
        auto* target = static_cast<FileDropTarget*>(fileDropTarget_);
        if (hwnd_) {
            EnumChildWindows(hwnd_, [](HWND child, LPARAM) -> BOOL {
                RevokeDragDrop(child);
                return TRUE;
            }, 0);
            RevokeDragDrop(hwnd_);
        }
        target->Release();
        fileDropTarget_ = nullptr;
    }

    // 清理JS队列
    {
        std::lock_guard<std::mutex> lock(jsQueueMutex_);
        while (!jsQueue_.empty()) jsQueue_.pop();
    }

    // 注销WebView2事件处理器
    if (webview_) {
        ComPtr<ICoreWebView2_2> webview2;
        if (SUCCEEDED(webview_->QueryInterface(IID_PPV_ARGS(&webview2)))) {
            webview2->remove_WebResourceRequested(event_tokens_.impl->webResourceRequestedToken);
            webview2->remove_WebMessageReceived(event_tokens_.impl->webMessageReceivedToken);
        }
        webview_->remove_NavigationCompleted(event_tokens_.impl->navigationCompletedToken);
    }

    if (controller_) {
        controller_->Release();
        controller_ = nullptr;
    }
    if (webview_) {
        webview_->Release();
        webview_ = nullptr;
    }
    if (env_) {
        env_->Release();
        env_ = nullptr;
    }
}

// ============================================================================
// 辅助函数 - 正确的UTF-8 <-> Wide转换
// ============================================================================
static std::wstring Utf8ToWide(const std::string& str) {
    if (str.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, nullptr, 0);
    std::wstring result(len - 1, 0);
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, result.data(), len);
    return result;
}

static std::string WideToUtf8(const std::wstring& str) {
    if (str.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, str.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string result(len - 1, 0);
    WideCharToMultiByte(CP_UTF8, 0, str.c_str(), -1, result.data(), len, nullptr, nullptr);
    return result;
}

// ============================================================================
// WebView2 Runtime 可用性检测
// ============================================================================
static bool IsWebView2RuntimeAvailable(std::wstring* outVersion = nullptr) {
    // 查询系统是否安装了 Microsoft Edge WebView2 Runtime
    // 返回 S_OK 且 versionInfo 非空表示可用
    LPWSTR versionInfo = nullptr;
    HRESULT hr = GetAvailableCoreWebView2BrowserVersionString(nullptr, &versionInfo);
    bool available = SUCCEEDED(hr) && versionInfo != nullptr;
    if (available && outVersion) {
        *outVersion = versionInfo;
    }
    if (versionInfo) {
        CoTaskMemFree(versionInfo);
    }
    return available;
}

// 友好的提示对话框：当机器上缺少 WebView2 Runtime 时显示
static void ShowWebView2MissingMessage(HWND hwnd) {
    std::wstring title = L"缺少 WebView2 运行时";
    std::wstring msg =
        L"无法启动应用：当前系统未检测到 Microsoft Edge WebView2 Runtime。\n\n"
        L"TauriCPP 依赖 WebView2 来渲染界面。请按以下步骤安装后重试：\n\n"
        L"1. 访问官方下载页面：\n"
        L"   https://go.microsoft.com/fwlink/p/?LinkId=2124703\n"
        L"2. 下载并运行 “Evergreen Bootstrapper（常青版引导程序）”。\n"
        L"3. 安装完成后重新启动本程序。\n\n"
        L"提示：Windows 10/11 通常已预装；若被卸载或禁用，则需手动安装。";

    // Windows 7 不支持常青版，需安装最后一个支持的固定版本
    if (IsWindows7OrGreater() && !IsWindows8OrGreater()) {
        msg +=
            L"\n注意：当前为 Windows 7 系统，常青版 Bootstrapper 已不再支持。\n"
            L"请安装最后一个支持 Win7 的固定版本：\n"
            L"  WebView2 Runtime 109.0.1518.140\n"
            L"  下载地址：\n"
            L"  https://developer.microsoft.com/zh-cn/microsoft-edge/webview2/\n"
            L"  (选择 “Fixed Version”，版本号 109.0.1518.140)";
    }

    MessageBoxW(hwnd, msg.c_str(), title.c_str(), MB_OK | MB_ICONWARNING);
}

// ============================================================================
// 无边框窗口的缩放边缘宽度（按 DPI 缩放，3 逻辑像素）
// ============================================================================
int Window::GetResizeBorderWidth() const {
    static auto getDpiForWindow = reinterpret_cast<UINT(WINAPI*)(HWND)>(
        ::GetProcAddress(::GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    const UINT dpi = (getDpiForWindow && hwnd_) ? getDpiForWindow(hwnd_) : 96;
    return MulDiv(3, dpi, 96);
}

// ============================================================================
// 无边框窗口的边缘缩放
//
// WebView 铺满整个客户区后，鼠标命中会被 WebView2 的子窗口吃掉 —— 而这些子窗口
// （Chrome_WidgetWin_1、Intermediate D3D Window）分别属于浏览器进程和 GPU 进程，
// 跨进程既不能子类化，父窗口也收不到边缘的 WM_NCHITTEST。
//
// 试过但不可行的方案：在边缘叠 alpha=0 的 layered 子窗口。layered 窗口的 alpha 为 0
// 时对命中测试是透明的（鼠标直接穿过），拿不到 WM_SETCURSOR / WM_LBUTTONDOWN。
//
// 最终方案与 Tauri / Electron 一致：页面铺满窗口（视觉上没有任何边条），由前端在
// 四条边 / 四个角放命中区，pointerdown 时调用 window.start_resize，这里把
// WM_NCLBUTTONDOWN + HT* 发给顶层窗口，交给系统进入原生缩放循环。
// 好处：缩放、DPI、最大化还原、Aero Snap 全部是系统原生行为。
// ============================================================================
void Window::StartResize(const std::string& direction) {
    if (!hwnd_) return;

    WPARAM code = 0;
    if (direction == "left")             code = HTLEFT;
    else if (direction == "right")       code = HTRIGHT;
    else if (direction == "top")         code = HTTOP;
    else if (direction == "bottom")      code = HTBOTTOM;
    else if (direction == "top-left")    code = HTTOPLEFT;
    else if (direction == "top-right")   code = HTTOPRIGHT;
    else if (direction == "bottom-left") code = HTBOTTOMLEFT;
    else if (direction == "bottom-right")code = HTBOTTOMRIGHT;
    if (code == 0) return;

    // 最大化状态下没有可缩放边缘（与原生窗口一致）
    if (::IsZoomed(hwnd_)) return;

    POINT pt;
    ::GetCursorPos(&pt);
    ::ReleaseCapture();
    ::SendMessageW(hwnd_, WM_NCLBUTTONDOWN, code, MAKELPARAM(pt.x, pt.y));
}

// ============================================================================
// 计算WebView2布局矩形
// ============================================================================
RECT Window::GetWebViewBounds() const {
    // 客户区铺满整个窗口（WM_NCCALCSIZE 返回 0），WebView 也铺满客户区，不留内缩边条。
    // 边缘缩放由前端边缘命中区调用 StartResize() 交给系统原生缩放。
    RECT bounds;
    GetClientRect(hwnd_, &bounds);
    return bounds;
}

// ============================================================================
// 创建Win32原生窗口
// ============================================================================
bool Window::CreateNativeWindow() {
    EnsurePerMonitorDpiAwareV2();

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandle(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    // 使用配置的背景色作为窗口类背景，消除白色闪烁
    wc.hbrBackground = CreateSolidBrush(config_.bg_color);
    wc.lpszClassName = L"TauriCPPWindowClass";

    static bool registered = false;
    if (!registered) {
        RegisterClassExW(&wc);
        registered = true;
    }

    DWORD style = WS_OVERLAPPEDWINDOW;
    if (!config_.decorations) {
        // 必须用 WS_POPUP：overlapped 类型窗口即使清掉 WS_CAPTION，
        // CreateWindowEx 仍会隐式补回标题栏。保留缩放边框/最大化/系统菜单，
        // 以支持原生缩放、Aero Snap、按工作区最大化、任务栏按钮与 DWM 阴影
        style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU;
    }
    if (!config_.resizable) {
        style &= ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
    }

    // 根据窗口目标显示位置的 DPI 将"设计尺寸"换算为实际物理像素尺寸
    // 设计尺寸约定：以 96 DPI (100%) 为基准（即 CSS 逻辑像素）
    UINT targetDpi = 96;
    {
        // 创建一个隐藏临时窗口以获得准确的 WMDPICHANGED 前的屏幕DPI；
        // 更简单：直接用主显示器的 DPI，窗口创建后系统会再次发送 WM_DPICHANGED。
        typedef UINT(WINAPI* PGetDpiForSystem)();
        auto getDpiForSystem = reinterpret_cast<PGetDpiForSystem>(
            ::GetProcAddress(::GetModuleHandleW(L"user32.dll"), "GetDpiForSystem"));
        if (getDpiForSystem) {
            targetDpi = getDpiForSystem();
        }
    }
    const int baseDpi = 96;
    int scaledWidth = MulDiv(config_.width, targetDpi, baseDpi);
    int scaledHeight = MulDiv(config_.height, targetDpi, baseDpi);

    RECT rect = { 0, 0, scaledWidth, scaledHeight };
    // 注意：AdjustWindowRect 非 DPI 感知，使用 DPI 感知版本（Win10 1607+），
    // 若不可用则退回 AdjustWindowRect，DPI 差异由 WM_DPICHANGED 补偿。
    typedef BOOL(WINAPI* PAdjustWindowRectExForDpi)(LPRECT, DWORD, BOOL, DWORD, UINT);
    auto adjustForDpi = reinterpret_cast<PAdjustWindowRectExForDpi>(
        ::GetProcAddress(::GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi"));
    DWORD exStyle = config_.always_on_top ? WS_EX_TOPMOST : 0;
    // 无边框时 WM_NCCALCSIZE 让客户区==窗口矩形，无需再为非客户区预留尺寸
    if (config_.decorations) {
        if (adjustForDpi) {
            adjustForDpi(&rect, style, FALSE, exStyle, targetDpi);
        } else {
            AdjustWindowRectEx(&rect, style, FALSE, exStyle);
        }
    }

    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    if (config_.center) {
        int screenW = GetSystemMetrics(SM_CXSCREEN);
        int screenH = GetSystemMetrics(SM_CYSCREEN);
        x = (screenW - (rect.right - rect.left)) / 2;
        y = (screenH - (rect.bottom - rect.top)) / 2;
    }

    // 关键：创建时不显示窗口（不传WS_VISIBLE），等WebView2导航完成后再显示
    hwnd_ = CreateWindowExW(
        exStyle,
        wc.lpszClassName,
        Utf8ToWide(config_.title).c_str(),
        style, x, y,
        rect.right - rect.left, rect.bottom - rect.top,
        nullptr, nullptr, wc.hInstance, this
    );

    if (hwnd_ && !config_.decorations) {
        // 无边框：彻底去掉 DWM 合成的 1px 边框细线（DWMWA_COLOR_NONE）。
        // 缩放不受影响：WebView 虽然铺满客户区，但四周叠了 4 个透明命中条
        // （见 StartResize），鼠标落在边缘时会转成原生缩放。
        COLORREF borderColor = DWMWA_COLOR_NONE;
        if (SUCCEEDED(DwmSetWindowAttribute(hwnd_, DWMWA_BORDER_COLOR, &borderColor, sizeof(borderColor)))) {
            // 恢复 Win11 圆角（NONE 会连带去掉，需显式恢复）
            DWORD cornerPref = DWMWCP_ROUND;
            DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));
        } else {
            // Win10 兜底：将 DWM 边框向客户区扩展 1px，由 WebView 内容覆盖该像素；
            // 同时保留 DWM 阴影与原生缩放边框行为
            MARGINS margins = {1, 1, 1, 1};
            DwmExtendFrameIntoClientArea(hwnd_, &margins);
        }
    }

    return hwnd_ != nullptr;
}

// ============================================================================
// 窗口过程
// ============================================================================
LRESULT CALLBACK Window::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Window* self = nullptr;

    if (msg == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCT*>(lParam);
        self = reinterpret_cast<Window*>(cs->lpCreateParams);
        SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<Window*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
    }

    switch (msg) {
    case WM_GETMINMAXINFO: {
        // 无边框(WS_POPUP)窗口默认最大化会铺满整屏盖住任务栏，这里约束到工作区
        if (self && !self->config_.decorations) {
            LRESULT def = DefWindowProcW(hwnd, msg, wParam, lParam);
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            MONITORINFO mi = {};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
                mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
                mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
                mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
                mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
            }
            return def;
        }
        break;
    }

    case WM_NCCALCSIZE: {
        // 无边框：客户区铺满整个窗口矩形，消除顶部/四周的非客户区细边
        if (wParam && self && !self->config_.decorations) {
            return 0;
        }
        break;
    }

    case WM_NCHITTEST: {
        // 客户区铺满后默认命中测试不再提供缩放边框，这里手动补边缘命中。
        // 正常情况下边缘的鼠标被 WebView 吃掉，由前端命中区调用 StartResize()
        // 转发 WM_NCLBUTTONDOWN；走不到这里。这段是 WebView 尚未创建时的兜底，
        // 保证窗口在任何时刻都能从边缘缩放。
        if (self && !self->config_.decorations && !IsZoomed(hwnd)) {
            const int b = self->GetResizeBorderWidth();
            RECT wr;
            GetWindowRect(hwnd, &wr);
            const int x = GET_X_LPARAM(lParam);
            const int y = GET_Y_LPARAM(lParam);
            const bool left = x < wr.left + b;
            const bool right = x >= wr.right - b;
            const bool top = y < wr.top + b;
            const bool bottom = y >= wr.bottom - b;
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            return HTCLIENT;
        }
        break;
    }

    case WM_SIZE: {
        if (self && self->controller_) {
            self->controller_->put_Bounds(self->GetWebViewBounds());
        }
        if (self && self->on_resize_ && wParam != SIZE_MINIMIZED) {
            RECT clientRect;
            GetClientRect(hwnd, &clientRect);
            self->on_resize_(clientRect.right, clientRect.bottom);
        }
        if (self) {
            if (wParam == SIZE_MINIMIZED && self->on_minimize_) {
                self->on_minimize_();
            }
            if (wParam == SIZE_MAXIMIZED && self->on_maximize_) {
                self->on_maximize_();
            }
        }
        return 0;
    }

    case WM_DPICHANGED: {
        // DPI 变化（拖到不同缩放比例的屏幕）：重新调整窗口尺寸 + WebView2 bounds
        // 确保 WebView2 始终以物理像素渲染，避免位图拉伸导致模糊
        if (self) {
            UINT newDpi = LOWORD(wParam);
            RECT* suggested = reinterpret_cast<RECT*>(lParam);
            if (suggested) {
                SetWindowPos(hwnd, nullptr,
                    suggested->left, suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
            }
            if (self->controller_) {
                self->controller_->put_Bounds(self->GetWebViewBounds());
            }
            (void)newDpi;
        }
        return 0;
    }

    case WM_ACTIVATE:
        if (self && self->on_focus_ && LOWORD(wParam) != WA_INACTIVE) {
            self->on_focus_();
        }
        return 0;

    case WM_TAURICP_EXECUTE_JS:
        if (self) {
            self->ExecuteJsFromQueue();
        }
        return 0;

    case WM_CLOSE:
        if (self && self->on_close_) {
            if (!self->on_close_()) {
                // 用户回调拒绝关闭
                return 0;
            }
        }
        break;

    case WM_DESTROY:
        if (self) {
            self->shutting_down_ = true;
        }
        PostQuitMessage(0);
        return 0;

    case WM_KEYDOWN:
        // F12 切换 DevTools
        if (self && wParam == VK_F12 && self->config_.devtools) {
            self->ToggleDevTools();
        }
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ============================================================================
// 设置WebView2默认背景色 - 消除白屏核心方案
// ============================================================================
void Window::SetWebViewBackgroundColor() {
    if (!controller_) return;

    // 使用 ICoreWebView2Controller2 设置默认背景色
    // 这样 WebView2 在页面加载前就显示指定颜色而非白色
    ComPtr<ICoreWebView2Controller2> controller2;
    if (SUCCEEDED(controller_->QueryInterface(IID_PPV_ARGS(&controller2)))) {
        COREWEBVIEW2_COLOR bgColor;
        bgColor.A = 255;
        bgColor.R = GetRValue(config_.bg_color);
        bgColor.G = GetGValue(config_.bg_color);
        bgColor.B = GetBValue(config_.bg_color);
        controller2->put_DefaultBackgroundColor(bgColor);
    }
}

// ============================================================================
// 初始化WebView2
// ============================================================================
bool Window::InitWebView() {
    // 使用exe名称作为稳定的基础路径，确保IndexedDB等持久数据跨启动保留
    WCHAR tempDir[MAX_PATH];
    GetTempPathW(MAX_PATH, tempDir);
    WCHAR exePath[MAX_PATH];
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    WCHAR* exeName = wcsrchr(exePath, L'\\');
    exeName = exeName ? exeName + 1 : exePath;
    std::wstring userDataFolder = std::wstring(tempDir) + L"tauricpp_" + exeName;
    CreateDirectoryW(userDataFolder.c_str(), nullptr);

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, userDataFolder.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(result)) return result;

                env_ = env;
                env_->AddRef();

                env->CreateCoreWebView2Controller(hwnd_,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                         [this](HRESULT result, ICoreWebView2Controller* controller) -> HRESULT {
                             if (FAILED(result)) return result;

                            controller_ = controller;
                            controller_->AddRef();

                            controller_->get_CoreWebView2(&webview_);
                            if (webview_) {
                                webview_->AddRef();
                            }

                            // 设置WebView布局（铺满客户区）
                            controller_->put_Bounds(GetWebViewBounds());

                            // UI 线程初始化 OLE（WebView2 要求 STA）
                            OleInitialize(nullptr);

                            // ★ 外部文件拖入（opt-in，默认关闭）：用自定义 IDropTarget 接管子窗口的拖放，
                            // 以便拿到被拖文件的真实路径并通过 file-dropped 事件发给前端。
                            // 代价：外部拖入与页面内 HTML5 drag & drop 共用同一个 HWND 的拖放目标，
                            // 接管后页面内的 dragstart/drop 不再触发，因此默认不开启。
                            if (config_.enable_file_drop) {
                                auto* dropTarget = new FileDropTarget(hwnd_);
                                fileDropTarget_ = dropTarget;
                                // 撤销所有子窗口的 OLE 拖拽，并注册我们自己的
                                struct EnumData { IDropTarget* target; };
                                EnumData data{ dropTarget };
                                EnumChildWindows(hwnd_, [](HWND child, LPARAM lParam) -> BOOL {
                                    RevokeDragDrop(child);
                                    auto* d = reinterpret_cast<EnumData*>(lParam);
                                    RegisterDragDrop(child, d->target);
                                    return TRUE;
                                }, reinterpret_cast<LPARAM>(&data));
                            }

                            // ★ 关键：设置WebView2默认背景色，消除白屏闪烁
                            SetWebViewBackgroundColor();

                            // 设置虚拟主机名映射（将tauricpp://映射到虚拟文件系统）
                            SetupResourceInterception();

                            // 设置通信桥接
                            SetupBridge();

                            // 导航到起始URL
                            webview_->Navigate(Utf8ToWide(config_.start_url).c_str());

                            // ★ 导航完成后刷新WebView布局
                            webview_->add_NavigationCompleted(
                                Callback<ICoreWebView2NavigationCompletedEventHandler>(
                                    [this](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                                        // 导航完成后重新设置bounds确保WebView正确布局
                                        if (controller_) {
                                            controller_->put_Bounds(GetWebViewBounds());
                                        }
                                        return S_OK;
                                    }
                                ).Get(),
                                &event_tokens_.impl->navigationCompletedToken
                            );

                            webview_ready_ = true;

                            return S_OK;
                        }
                    ).Get()
                );
                return S_OK;
            }
        ).Get()
    );

    // 异步初始化，不等待（WebView2回调在消息循环中分发）
    return SUCCEEDED(hr);
}

// ============================================================================
// 设置WebResourceRequested拦截 - 核心防泄露机制
// ============================================================================
void Window::SetupResourceInterception() {
    if (!webview_) return;

    // 方案：SetVirtualHostNameToFolderMapping 映射到实际前端目录
    // 这样 WebView2 识别 tauricpp.app 为本地域名，不会发起真实网络请求
    // WebResourceRequested 拦截请求，优先从 VirtualFS 内存提供内容
    // 如果 VirtualFS 中没有（开发阶段未加载），则回退到文件系统映射

    ComPtr<ICoreWebView2_3> webview3;
    if (SUCCEEDED(webview_->QueryInterface(IID_PPV_ARGS(&webview3)))) {
        // 映射到 exe 旁边的 sample/frontend 目录（作为兜底）
        // 生产环境中 VirtualFS 从 exe 资源加载，此目录可以不存在
        WCHAR exePath[MAX_PATH];
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        // 获取 exe 所在目录
        WCHAR* lastSlash = wcsrchr(exePath, L'\\');
        if (lastSlash) *lastSlash = L'\0';

        // 始终映射虚拟主机名
        std::wstring frontendDir;

        // ★ 修复：只要 VirtualFS 里有资源（EXE 内嵌），就优先用 VirtualFS 内容。
        //  Windows 的 SetVirtualHostNameToFolderMapping 优先级高于 WebResourceRequested，
        //  若映射到某个固定的文件系统目录（如 sample/frontend），拦截回调根本不会触发，
        //  导致所有 EXE 都显示同一个目录的内容。
        //  因此把各自的 VirtualFS 内容写入进程专属临时目录，确保不同 EXE 完全隔离。
        bool hasVfsResources = !VirtualFS::Instance().GetAllPaths().empty();

        // VirtualFS 为空时（纯开发模式），才回退到文件系统目录
        if (!hasVfsResources) {
            std::vector<std::wstring> candidates = {
                std::wstring(exePath) + L"\\..\\..\\sample\\frontend",
                std::wstring(exePath) + L"\\frontend",
            };

            for (const auto& cand : candidates) {
                WCHAR absPath[MAX_PATH];
                if (GetFullPathNameW(cand.c_str(), MAX_PATH, absPath, nullptr)) {
                    if (GetFileAttributesW(absPath) != INVALID_FILE_ATTRIBUTES) {
                        frontendDir = absPath;
                        break;
                    }
                }
            }
        }

        // 将VirtualFS内容写入进程专属临时目录
        if (hasVfsResources) {
            WCHAR tempDir[MAX_PATH];
            GetTempPathW(MAX_PATH, tempDir);
            std::wstring vfsDir = std::wstring(tempDir) + L"tauricpp_vfs_" + std::to_wstring(GetCurrentProcessId());
            CreateDirectoryW(vfsDir.c_str(), nullptr);
            frontendDir = vfsDir;

            // 将VirtualFS中的所有文件写入临时目录
            auto paths = VirtualFS::Instance().GetAllPaths();
            for (const auto& vpath : paths) {
                VirtualFS::VFile file;
                if (VirtualFS::Instance().FindFile(vpath, file)) {
                    // 使用正确的UTF-8转Wide转换
                    std::wstring wPath = Utf8ToWide(vpath);
                    // 去掉开头的 /
                    if (!wPath.empty() && wPath[0] == L'/') wPath = wPath.substr(1);
                    // 将 / 替换为 \，确保 Windows 路径正确
                    for (auto& ch : wPath) {
                        if (ch == L'/') ch = L'\\';
                    }
                    std::wstring fullPath = vfsDir + L"\\" + wPath;

                    // 创建子目录
                    std::wstring dirPart = fullPath.substr(0, fullPath.rfind(L'\\'));
                    for (size_t pos = vfsDir.size(); pos < dirPart.size(); ) {
                        pos = dirPart.find(L'\\', pos);
                        if (pos == std::wstring::npos) pos = dirPart.size();
                        std::wstring subDir = dirPart.substr(0, pos);
                        CreateDirectoryW(subDir.c_str(), nullptr);
                        pos++;
                    }

                    // 写入文件
                    HANDLE hFile = CreateFileW(fullPath.c_str(), GENERIC_WRITE, 0,
                        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (hFile != INVALID_HANDLE_VALUE) {
                        DWORD written = 0;
                        WriteFile(hFile, file.data.data(), (DWORD)file.data.size(), &written, nullptr);
                        CloseHandle(hFile);
                    }
                }
            }
        }

        webview3->SetVirtualHostNameToFolderMapping(
            L"tauricpp.app",
            frontendDir.c_str(),
            COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW
        );
    }

    // 拦截所有 tauricpp.app 请求，从内存VirtualFS提供内容
    ComPtr<ICoreWebView2_2> webview2;
    HRESULT hrQ2 = webview_->QueryInterface(IID_PPV_ARGS(&webview2));
    if (SUCCEEDED(hrQ2)) {
        webview2->AddWebResourceRequestedFilter(L"https://tauricpp.app/*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);

        webview2->add_WebResourceRequested(
            Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                [this](ICoreWebView2* sender, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                    ComPtr<ICoreWebView2WebResourceRequest> request;
                    args->get_Request(&request);

                    LPWSTR uriW = nullptr;
                    request->get_Uri(&uriW);
                    std::string uri = WideToUtf8(uriW);
                    CoTaskMemFree(uriW);

                    // 解析虚拟路径：https://tauricpp.app/path -> /path
                    const std::string scheme = "https://tauricpp.app";
                    std::string vpath;
                    if (uri.find(scheme) == 0) {
                        vpath = uri.substr(scheme.size());
                        auto qpos = vpath.find('?');
                        if (qpos != std::string::npos) vpath = vpath.substr(0, qpos);
                        auto hpos = vpath.find('#');
                        if (hpos != std::string::npos) vpath = vpath.substr(0, hpos);
                        if (vpath.empty() || vpath[0] != '/') vpath = "/" + vpath;
                    } else {
                        return S_OK;
                    }

                    // 从虚拟文件系统查找
                    VirtualFS::VFile file;
                    bool vfsFound = VirtualFS::Instance().FindFile(vpath, file);
                    if (!vfsFound) {
                        // SPA回退：如果找不到文件且不是资源文件，返回index.html
                        // 这使得前端路由（如 /settings, /about）可以正常工作
                        bool isStaticAsset = vpath.rfind('.') != std::string::npos;
                        // 排除常见静态资源扩展名
                        static const char* assetExts[] = {
                            ".js", ".css", ".png", ".jpg", ".jpeg", ".gif",
                            ".svg", ".ico", ".woff", ".woff2", ".ttf", ".otf",
                            ".wasm", ".json", ".xml", ".txt", ".webp", ".map", nullptr
                        };
                        bool isAsset = false;
                        for (auto ext = assetExts; *ext; ++ext) {
                            if (vpath.size() >= strlen(*ext) &&
                                _stricmp(vpath.c_str() + vpath.size() - strlen(*ext), *ext) == 0) {
                                isAsset = true;
                                break;
                            }
                        }

                        if (!isAsset && VirtualFS::Instance().FindFile("/index.html", file)) {
                            // SPA fallback - 返回index.html
                        } else {
                            // VirtualFS 中没有，让 WebView2 从文件系统映射获取（兜底）
                            return S_OK;
                        }
                    }

                    // 从内存提供内容，覆盖文件系统映射
                    HGLOBAL hGlobal = GlobalAlloc(GMEM_MOVEABLE, file.data.size());
                    if (!hGlobal) return E_OUTOFMEMORY;
                    void* pData = GlobalLock(hGlobal);
                    memcpy(pData, file.data.data(), file.data.size());
                    GlobalUnlock(hGlobal);

                    ComPtr<IStream> stream;
                    CreateStreamOnHGlobal(hGlobal, TRUE, &stream);

                    std::wstring headers = L"Content-Type: " + Utf8ToWide(file.mime_type) + L"\r\n"
                                         + L"Access-Control-Allow-Origin: *\r\n"
                                         + L"Cache-Control: no-cache";

                    ComPtr<ICoreWebView2WebResourceResponse> response;
                    if (env_) {
                        env_->CreateWebResourceResponse(
                            stream.Get(), 200, L"OK", headers.c_str(), &response
                        );
                        args->put_Response(response.Get());
                    }

                    return S_OK;
                }
            ).Get(),
            &event_tokens_.impl->webResourceRequestedToken
        );
    }
}

// ============================================================================
// 设置通信桥接
// ============================================================================
void Window::SetupBridge() {
    if (!webview_) return;

    // 设置Bridge的JS执行回调
    Bridge::Instance().SetExecuteJsCallback([this](const std::string& js) {
        ExecuteJs(js);
    });

    // 监听来自前端的消息
    ComPtr<ICoreWebView2_2> webview2;
    if (SUCCEEDED(webview_->QueryInterface(IID_PPV_ARGS(&webview2)))) {
        webview2->add_WebMessageReceived(
            Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                [](ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                    LPWSTR msgW = nullptr;
                    args->get_WebMessageAsJson(&msgW);
                    std::string msgJson = WideToUtf8(msgW);
                    CoTaskMemFree(msgW);

                    try {
                        auto parsed = nlohmann::json::parse(msgJson);
                        nlohmann::json msg;
                        if (parsed.is_string()) {
                            msg = nlohmann::json::parse(parsed.get<std::string>());
                        } else {
                            msg = parsed;
                        }

                        if (msg.contains("__tauricpp_invoke") && msg["__tauricpp_invoke"].get<bool>()) {
                            int id = msg["id"].get<int>();
                            std::string cmd = msg["cmd"].get<std::string>();
                            std::string argsStr = msg["args"].dump();

                            std::string resultJson = Bridge::Instance().HandleInvoke(cmd, argsStr);

                            // 将结果发回前端
                            nlohmann::json response;
                            response["__tauricpp_result"] = true;
                            response["id"] = id;
                            try {
                                response["result"] = nlohmann::json::parse(resultJson);
                            } catch (...) {
                                response["result"] = resultJson;
                            }

                            // Use replace error handler to avoid type_error.316 on non-UTF-8 strings
                            std::string responseStr = response.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
                            sender->PostWebMessageAsJson(Utf8ToWide(responseStr).c_str());
                        }
                    } catch (const std::exception&) {}

                    return S_OK;
                }
            ).Get(),
            &event_tokens_.impl->webMessageReceivedToken
        );
    }

    // 在文档创建时注入桥接JS（在页面脚本执行之前）
    ComPtr<ICoreWebView2_5> webview5;
    bool hasV5 = SUCCEEDED(webview_->QueryInterface(IID_PPV_ARGS(&webview5)));
    if (hasV5) {
        std::string bridgeJs = Bridge::GetBridgeJs();
        webview5->AddScriptToExecuteOnDocumentCreated(
            Utf8ToWide(bridgeJs).c_str(), nullptr
        );
        // 无边框模式：在 <html> 上标记 frameless，前端据此显示自绘标题栏；
        // 系统标题栏模式下不标记，前端会隐藏自绘标题栏避免双标题栏
        if (!config_.decorations) {
            webview5->AddScriptToExecuteOnDocumentCreated(
                L"document.documentElement.classList.add('tauricpp-frameless');", nullptr);
        }
    } else {
        // 回退：导航完成后注入桥接JS
        webview_->add_NavigationCompleted(
            Callback<ICoreWebView2NavigationCompletedEventHandler>(
                [](ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                    std::string bridgeJs = Bridge::GetBridgeJs();
                    sender->ExecuteScript(Utf8ToWide(bridgeJs).c_str(), nullptr);
                    return S_OK;
                }
            ).Get(),
            &event_tokens_.impl->sourceChangedToken  // 复用sourceChangedToken作为回退令牌
        );
    }

    // 无边框模式：导航完成后（DOM 已就绪，documentElement 必然存在）在 <html> 上
    // 标记 frameless，确保自绘标题栏的 CSS 规则生效；文档创建期注入作为无闪烁补充，
    // 二者互为兜底（文档创建期 documentElement 偶发不可用的情况由这里兜底）。
    if (!config_.decorations) {
        webview_->add_NavigationCompleted(
            Callback<ICoreWebView2NavigationCompletedEventHandler>(
                [](ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                    sender->ExecuteScript(
                        L"document.documentElement.classList.add('tauricpp-frameless');", nullptr);
                    return S_OK;
                }
            ).Get(),
            &event_tokens_.impl->navigationCompletedToken
        );
    }
}

// ============================================================================
// 执行JS - 通过PostMessage投递到UI线程安全执行
// ============================================================================
void Window::ExecuteJs(const std::string& js) {
    if (shutting_down_ || !hwnd_) return;

    // 入队JS字符串
    {
        std::lock_guard<std::mutex> lock(jsQueueMutex_);
        jsQueue_.push(js);
    }
    // 通知UI线程处理
    PostMessageW(hwnd_, WM_TAURICP_EXECUTE_JS, 0, 0);
}

// 在UI线程处理JS执行队列
void Window::ExecuteJsFromQueue() {
    if (!webview_ || !webview_ready_ || shutting_down_) return;
    
    while (true) {
        std::string js;
        {
            std::lock_guard<std::mutex> lock(jsQueueMutex_);
            if (jsQueue_.empty()) break;
            js = jsQueue_.front();
            jsQueue_.pop();
        }
        // Log first 80 chars for debugging
        std::string jsPreview = js.substr(0, 80);
        char buf[256];
        snprintf(buf, sizeof(buf), "[TauriCPP] ExecuteJsFromQueue: (len=%zu): %s\n", js.size(), jsPreview.c_str());
        OutputDebugStringA(buf);
        webview_->ExecuteScript(Utf8ToWide(js).c_str(), nullptr);
    }
}

// ============================================================================
// 窗口操作API
// ============================================================================
void Window::SetTitle(const std::string& title) {
    if (hwnd_) {
        SetWindowTextW(hwnd_, Utf8ToWide(title).c_str());
    }
}

void Window::SetSize(int width, int height) {
    if (!hwnd_) return;
    RECT rect = { 0, 0, width, height };
    if (config_.decorations) {
        DWORD style = GetWindowLongW(hwnd_, GWL_STYLE);
        AdjustWindowRect(&rect, style, FALSE);
    }
    SetWindowPos(hwnd_, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                 SWP_NOMOVE | SWP_NOZORDER);
}

void Window::SetPosition(int x, int y) {
    if (hwnd_) {
        SetWindowPos(hwnd_, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    }
}

void Window::SetAlwaysOnTop(bool on_top) {
    if (hwnd_) {
        HWND zIndex = on_top ? HWND_TOPMOST : HWND_NOTOPMOST;
        SetWindowPos(hwnd_, zIndex, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    }
}

void Window::SetResizable(bool resizable) {
    if (!hwnd_) return;
    DWORD style = GetWindowLongW(hwnd_, GWL_STYLE);
    if (resizable) {
        style |= WS_THICKFRAME | WS_MAXIMIZEBOX;
    } else {
        style &= ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
    }
    SetWindowLongW(hwnd_, GWL_STYLE, style);
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
}

void Window::SetIcon(HICON icon) {
    if (hwnd_ && icon) {
        SendMessageW(hwnd_, WM_SETICON, ICON_BIG, (LPARAM)icon);
        SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, (LPARAM)icon);
    }
}

void Window::Minimize() {
    if (hwnd_) ShowWindow(hwnd_, SW_MINIMIZE);
}

void Window::Maximize() {
    if (hwnd_) ShowWindow(hwnd_, SW_MAXIMIZE);
}

void Window::Restore() {
    if (hwnd_) ShowWindow(hwnd_, SW_RESTORE);
}

void Window::StartDrag() {
    if (!hwnd_) return;
    // 交给系统进入模态移动循环，拖动行为与原生标题栏一致（含 Aero Snap）
    ReleaseCapture();
    SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
}

bool Window::IsMinimized() const {
    return hwnd_ ? IsIconic(hwnd_) : false;
}

bool Window::IsMaximized() const {
    return hwnd_ ? IsZoomed(hwnd_) : false;
}

bool Window::IsFocused() const {
    return hwnd_ ? (GetForegroundWindow() == hwnd_) : false;
}

void Window::ToggleDevTools() {
    if (!webview_) return;
    ComPtr<ICoreWebView2_3> webview3;
    if (SUCCEEDED(webview_->QueryInterface(IID_PPV_ARGS(&webview3)))) {
        ComPtr<ICoreWebView2DevToolsProtocolEventReceiver> receiver;
        // 使用 CDP 命令切换 DevTools
        static bool devtools_open = false;
        if (devtools_open) {
            webview3->CallDevToolsProtocolMethod(L"Page.close", L"{}", nullptr);
        } else {
            webview3->CallDevToolsProtocolMethod(L"Page.enable", L"{}", nullptr);
            // 打开DevTools窗口
            ComPtr<ICoreWebView2_6> webview6;
            if (SUCCEEDED(webview_->QueryInterface(IID_PPV_ARGS(&webview6)))) {
                webview6->OpenDevToolsWindow();
            }
        }
        devtools_open = !devtools_open;
    }
}

// ============================================================================
// 从队列取出并执行JS（必须在UI线程调用）
// ============================================================================
// ============================================================================
// 运行
// ============================================================================
int Window::Run() {
    if (!CreateNativeWindow()) return -1;

    // 记录主线程ID
    mainThreadId_ = GetCurrentThreadId();

    // 立即显示窗口（背景色已通过SetWebViewBackgroundColor和窗口类画刷设置为深色）
    // 这样用户立刻看到窗口，而不是等WebView2初始化
    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);

    // 启动前检测 WebView2 Runtime 是否可用，缺失则给出友好提示
    if (!IsWebView2RuntimeAvailable()) {
        ShowWebView2MissingMessage(hwnd_);
        return -2;
    }

    if (!InitWebView()) return -1;

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    return static_cast<int>(msg.wParam);
}

void Window::Close() {
    if (hwnd_) {
        PostMessage(hwnd_, WM_CLOSE, 0, 0);
    }
}

} // namespace tauricpp
