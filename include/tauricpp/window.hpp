#pragma once
#include <string>
#include <functional>
#include <memory>
#include <atomic>
#include <queue>
#include <mutex>
#include <Windows.h>

// WebView2 前向声明
struct ICoreWebView2;
struct ICoreWebView2Controller;
struct ICoreWebView2Environment;
struct ICoreWebView2WebResourceRequest;
struct ICoreWebView2WebResourceResponse;

namespace tauricpp {

class Bridge;

/// 窗口类 - 封装Win32窗口 + WebView2
/// 核心功能：
/// 1. 创建Win32原生窗口
/// 2. 初始化WebView2环境
/// 3. 拦截WebResourceRequested，从VirtualFS提供内容
/// 4. 桥接Bridge实现双向通信
class Window {
public:
    using CloseCallback = std::function<bool()>;  ///< 返回true允许关闭，false阻止关闭
    using ResizeCallback = std::function<void(int w, int h)>;
    using MinimizeCallback = std::function<void()>;
    using MaximizeCallback = std::function<void()>;
    using FocusCallback = std::function<void()>;

    struct Config {
        std::string title = "TauriCPP App";
        int width = 1024;
        int height = 768;
        bool center = true;
        bool resizable = true;
        bool always_on_top = false;
        bool decorations = true;        ///< 是否显示系统标题栏；false 时由前端自绘，需配合 StartDrag 拖动
        /// 是否接管窗口的 OLE 拖放，以接收外部拖入文件的真实路径（触发 file-dropped 事件）。
        /// 注意：外部拖入与页面内 HTML5 drag & drop 共用同一个 HWND 的拖放目标，开启后
        /// 页面内的 dragstart/drop 将不再触发；只有在确实需要文件路径时才设为 true。
        bool enable_file_drop = false;
        bool devtools = false;          ///< 是否启用DevTools（F12切换）
        std::string start_url = "https://tauricpp.app/index.html";
        COLORREF bg_color = RGB(15, 12, 41);  ///< 默认背景色（匹配前端渐变起点），消除白屏
    };

    explicit Window(const Config& config = {});
    ~Window();

    // 禁止拷贝和移动
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    Window(Window&&) = delete;
    Window& operator=(Window&&) = delete;

    /// 显示窗口并进入消息循环（阻塞）
    int Run();

    /// 关闭窗口
    void Close();

    /// 执行JavaScript代码
    void ExecuteJs(const std::string& js);

    /// 从队列取出并执行JS（UI线程调用）
    void ExecuteJsFromQueue();

    /// 获取窗口句柄
    HWND GetHwnd() const { return hwnd_; }

    // ---- 窗口操作API ----
    void SetTitle(const std::string& title);
    void SetSize(int width, int height);
    void SetPosition(int x, int y);
    void SetAlwaysOnTop(bool on_top);
    void SetResizable(bool resizable);
    void SetIcon(HICON icon);
    void Minimize();
    void Maximize();
    void Restore();
    /// 开始拖动窗口（无边框模式下由前端在标题栏 mousedown 时调用，必须在UI线程）
    void StartDrag();
    /// 开始缩放窗口（无边框模式下由前端在边缘 pointerdown 时调用，必须在UI线程）
    /// @param direction "left"/"right"/"top"/"bottom"/"top-left"/"top-right"/"bottom-left"/"bottom-right"
    void StartResize(const std::string& direction);
    bool IsMinimized() const;
    bool IsMaximized() const;
    bool IsFocused() const;

    // ---- 窗口生命周期回调 ----
    void OnClose(CloseCallback cb) { on_close_ = std::move(cb); }
    void OnResize(ResizeCallback cb) { on_resize_ = std::move(cb); }
    void OnMinimize(MinimizeCallback cb) { on_minimize_ = std::move(cb); }
    void OnMaximize(MaximizeCallback cb) { on_maximize_ = std::move(cb); }
    void OnFocus(FocusCallback cb) { on_focus_ = std::move(cb); }

    /// 切换DevTools（F12也会触发）
    void ToggleDevTools();

private:
    /// 创建Win32窗口
    bool CreateNativeWindow();

    /// 初始化WebView2
    bool InitWebView();

    /// 设置WebResourceRequested拦截
    void SetupResourceInterception();

    /// 设置通信桥接
    void SetupBridge();

    /// 设置WebView2默认背景色（消除白屏闪烁）
    void SetWebViewBackgroundColor();

    /// 计算WebView2的布局矩形：铺满客户区（无边框时客户区==窗口矩形）
    RECT GetWebViewBounds() const;

    /// 无边框窗口的缩放边缘宽度（3 逻辑像素，按 DPI 缩放）
    int GetResizeBorderWidth() const;

    /// Win32窗口过程
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    Config config_;
    HWND hwnd_ = nullptr;
    ICoreWebView2* webview_ = nullptr;
    ICoreWebView2Controller* controller_ = nullptr;
    ICoreWebView2Environment* env_ = nullptr;
    bool webview_ready_ = false;
    std::atomic<bool> shutting_down_{false};

    // 窗口生命周期回调
    CloseCallback on_close_;
    ResizeCallback on_resize_;
    MinimizeCallback on_minimize_;
    MaximizeCallback on_maximize_;
    FocusCallback on_focus_;

    // WebView2 事件令牌，用于注销
    struct EventTokens {
        EventTokens();
        ~EventTokens();
        struct Impl;
        std::unique_ptr<Impl> impl;
    } event_tokens_;

    // UI线程ID（用于投递JS执行）
    DWORD mainThreadId_ = 0;

    // 线程安全的JS执行队列
    std::mutex jsQueueMutex_;
    std::queue<std::string> jsQueue_;

    // 文件拖拽目标 (实际类型为 FileDropTarget*, 在 window.cpp 中定义)
    void* fileDropTarget_ = nullptr;
};

} // namespace tauricpp
