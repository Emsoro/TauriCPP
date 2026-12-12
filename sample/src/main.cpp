#include "tauricpp/app.hpp"
#include "tauricpp/dialog.hpp"
#include "tauricpp/clipboard.hpp"
#include <Windows.h>
#include <shellapi.h>
#include <thread>
#include <chrono>
#include <ctime>
#include <string>
#include <atomic>

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int) {
    // WebView2Loader 已静态链接，无需运行时加载DLL

    // 配置应用
    tauricpp::App::Config config;
    config.window_config.title = "TauriCPP - High-Speed Bridge";
    config.window_config.width = 900;
    config.window_config.height = 750;
    config.window_config.center = true;
    config.window_config.decorations = false;  // 隐藏系统标题栏，改用前端自绘标题栏
    config.window_config.bg_color = RGB(250, 248, 242);  // 匹配 GoldenDict 米白金主题，消除启动闪烁
    config.window_config.devtools = true;  // 启用DevTools，F12切换

    tauricpp::App app(config);

    // 注册前端可调用的命令
    auto& bridge = app.GetBridge();

    // greet 命令 - 问候
    bridge.RegisterCommand("greet", [](const nlohmann::json& args) -> nlohmann::json {
        std::string name = args.value("name", "World");
        return {{"message", "Hello, " + name + "! Welcome to TauriCPP!"}};
    });

    // add 命令 - 加法
    bridge.RegisterCommand("add", [](const nlohmann::json& args) -> nlohmann::json {
        int a = args.value("a", 0);
        int b = args.value("b", 0);
        return {{"result", a + b}, {"expression", std::to_string(a) + " + " + std::to_string(b) + " = " + std::to_string(a + b)}};
    });

    // echo 命令 - 回显
    bridge.RegisterCommand("echo", [](const nlohmann::json& args) -> nlohmann::json {
        std::string message = args.value("message", "");
        return {{"echo", message}, {"length", message.size()}, {"timestamp", std::time(nullptr)}};
    });

    // perf.ping - JS -> C++ 往返基准。只回传序号和负载长度，避免回程带宽掩盖测试结果
    bridge.RegisterCommand("perf.ping", [](const nlohmann::json& args) -> nlohmann::json {
        const int seq = args.value("seq", 0);
        std::size_t length = 0;
        if (args.contains("payload") && args["payload"].is_string()) {
            length = args["payload"].get<std::string>().size();
        }
        return {{"ok", true}, {"seq", seq}, {"length", length}};
    });

    // perf.emit - C++ -> JS 事件流基准。连续 Emit，前端统计收到的 perf.tick 事件数
    bridge.RegisterCommand("perf.emit", [&bridge](const nlohmann::json& args) -> nlohmann::json {
        int count = args.value("count", 100);
        if (count < 1) count = 1;
        if (count > 2000) count = 2000;  // 避免一次投递过多 ExecuteScript 拖垮 UI 线程
        for (int i = 0; i < count; ++i) {
            bridge.Emit("perf.tick", {{"i", i}});
        }
        return {{"emitted", count}};
    });

    // get_system_info 命令 - 获取系统信息
    bridge.RegisterCommand("get_system_info", [](const nlohmann::json& args) -> nlohmann::json {
        SYSTEM_INFO si;
        GetSystemInfo(&si);

        MEMORYSTATUSEX ms;
        ms.dwLength = sizeof(ms);
        GlobalMemoryStatusEx(&ms);

        return {
            {"cpu_cores", si.dwNumberOfProcessors},
            {"total_memory_mb", ms.ullTotalPhys / (1024 * 1024)},
            {"available_memory_mb", ms.ullAvailPhys / (1024 * 1024)},
            {"memory_load_percent", ms.dwMemoryLoad},
            {"architecture", si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? "x64" : "x86"},
            {"framework", "TauriCPP"},
            {"backend", "C++ + WebView2"},
            {"loading_mode", "VirtualFS Memory Stream (No Temp Files)"}
        };
    });

    // dialog.open 命令 - 打开文件选择对话框
    bridge.RegisterCommand("dialog.open", [](const nlohmann::json& args) -> nlohmann::json {
        tauricpp::Dialog::OpenOptions opts;
        opts.title = args.value("title", "Open File");
        if (args.contains("filters") && args["filters"].is_array()) {
            opts.filters.clear();
            for (const auto& f : args["filters"]) {
                opts.filters.push_back({f.value("name", "Files"), f.value("pattern", "*.*")});
            }
        }
        auto files = tauricpp::Dialog::OpenFile(nullptr, opts);
        nlohmann::json result;
        result["files"] = files;
        result["cancelled"] = files.empty();
        return result;
    });

    // dialog.save 命令 - 保存文件对话框
    bridge.RegisterCommand("dialog.save", [](const nlohmann::json& args) -> nlohmann::json {
        tauricpp::Dialog::SaveOptions opts;
        opts.title = args.value("title", "Save File");
        opts.default_filename = args.value("default_filename", "");
        auto path = tauricpp::Dialog::SaveFile(nullptr, opts);
        nlohmann::json result;
        result["path"] = path.value_or("");
        result["cancelled"] = !path.has_value();
        return result;
    });

    // dialog.pick_folder 命令 - 选择文件夹对话框（支持属性值）
    bridge.RegisterCommand("dialog.pick_folder", [](const nlohmann::json& args) -> nlohmann::json {
        tauricpp::Dialog::PickFolderOptions opts;
        opts.title = args.value("title", "Select Folder");
        opts.default_path = args.value("default_path", "");
        auto path = tauricpp::Dialog::PickFolder(nullptr, opts);
        nlohmann::json result;
        result["path"] = path.value_or("");
        result["cancelled"] = !path.has_value();
        return result;
    });

    // clipboard.read 命令
    bridge.RegisterCommand("clipboard.read", [](const nlohmann::json&) -> nlohmann::json {
        auto text = tauricpp::Clipboard::ReadText();
        return {{"text", text.value_or("")}, {"has_text", text.has_value()}};
    });

    // clipboard.write 命令
    bridge.RegisterCommand("clipboard.write", [](const nlohmann::json& args) -> nlohmann::json {
        std::string text = args.value("text", "");
        bool ok = tauricpp::Clipboard::WriteText(text);
        return {{"success", ok}};
    });

    // window manipulation commands
    bridge.RegisterCommand("window.minimize", [&app](const nlohmann::json&) -> nlohmann::json {
        app.GetWindow().Minimize();
        return {{"success", true}};
    });

    bridge.RegisterCommand("window.maximize", [&app](const nlohmann::json&) -> nlohmann::json {
        app.GetWindow().Maximize();
        return {{"success", true}};
    });

    bridge.RegisterCommand("window.restore", [&app](const nlohmann::json&) -> nlohmann::json {
        app.GetWindow().Restore();
        return {{"success", true}};
    });

    bridge.RegisterCommand("window.set_title", [&app](const nlohmann::json& args) -> nlohmann::json {
        app.GetWindow().SetTitle(args.value("title", ""));
        return {{"success", true}};
    });

    // 无边框窗口：前端在自绘标题栏按下鼠标时调用，交还给系统做原生拖动
    bridge.RegisterCommand("window.start_drag", [&app](const nlohmann::json&) -> nlohmann::json {
        app.GetWindow().StartDrag();
        return {{"success", true}};
    });

    bridge.RegisterCommand("window.start_resize", [&app](const nlohmann::json& args) -> nlohmann::json {
        app.GetWindow().StartResize(args.value("direction", std::string()));
        return {{"success", true}};
    });

    bridge.RegisterCommand("window.close", [&app](const nlohmann::json&) -> nlohmann::json {
        app.GetWindow().Close();
        return {{"success", true}};
    });

    bridge.RegisterCommand("window.is_maximized", [&app](const nlohmann::json&) -> nlohmann::json {
        return {{"maximized", app.GetWindow().IsMaximized()}};
    });

    bridge.RegisterCommand("window.toggle_maximize", [&app](const nlohmann::json&) -> nlohmann::json {
        bool was_maximized = app.GetWindow().IsMaximized();
        if (was_maximized) {
            app.GetWindow().Restore();
        } else {
            app.GetWindow().Maximize();
        }
        return {{"maximized", !was_maximized}};
    });

    // open_url 命令 - 用默认浏览器打开URL
    bridge.RegisterCommand("open_url", [](const nlohmann::json& args) -> nlohmann::json {
        std::string url = args.value("url", "");
        if (!url.empty()) {
            ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        return {{"success", !url.empty()}};
    });

    // 设置回调：窗口创建后启动后台事件推送线程
    // ★ 修复：使用原子bool控制线程退出，避免use-after-free
    static std::atomic<bool> g_running{true};
    app.OnSetup([](tauricpp::App& app) {
        // 设置窗口关闭回调
        app.GetWindow().OnClose([]() -> bool {
            g_running = false;  // 通知后台线程退出
            return true;        // 允许关闭
        });

        // 启动一个后台线程，定期向前端推送事件
        std::thread([&app]() {
            int counter = 0;
            while (g_running) {
                std::this_thread::sleep_for(std::chrono::seconds(5));
                if (!g_running) break;  // 再次检查，避免退出后发送事件
                counter++;
                app.GetBridge().Emit("timer", {
                    {"count", counter},
                    {"message", "Backend heartbeat #" + std::to_string(counter)}
                });
            }
        }).detach();
    });

    return app.Run();
}
