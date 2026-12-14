#include "Common.h"
#include "App.h"
#include "Util.h"

// 命令行第一个参数（双击视频文件时由外壳传进来）。引号/空格交给 CommandLineToArgvW 处理。
int APIENTRY wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    // 进程启动时刻：只有 [diag] startup=1 时才用得上（拆开"点开文件到看见窗口"的四段耗时）
    const unsigned long long t0 = GetTickCount64();
    std::wstring open;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        if (argc > 1 && argv[1] && argv[1][0]) open = argv[1];
        LocalFree(argv);
    }
    // 相对路径要按"当前目录"补全：外壳启动我们时 cwd 不一定是文件所在目录
    if (!open.empty()) {
        wchar_t full[MAX_PATH * 2]{};
        if (GetFullPathNameW(open.c_str(), (DWORD)(sizeof(full) / sizeof(full[0])), full, nullptr))
            open = full;
    }
    App app;
    // 兜一层：任何没被接住的 C++ 异常都在这里变成一句人话，而不是让进程无声消失。
    try {
        return app.Run(hInst, open, t0);
    } catch (const std::exception& e) {
        MessageBoxW(nullptr, Utf8ToWide(e.what()).c_str(), L"VideoPlayer 异常", MB_ICONERROR);
    } catch (...) {
        MessageBoxW(nullptr, L"未知异常", L"VideoPlayer 异常", MB_ICONERROR);
    }
    return 1;
}