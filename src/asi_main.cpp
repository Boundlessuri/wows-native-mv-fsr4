#include "bridge_stats.h"
#include <cstdio>
#include <cstdarg>
#include <mutex>

namespace Bridge {
    extern BridgeStats* g_stats;
    void SetLogger(void (*cb)(const char*));
    bool InstallHooks();
}

static std::mutex g_logM;
static void LogToFile(const char* s) {
    std::lock_guard<std::mutex> lk(g_logM);
    wchar_t p[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    wchar_t* sl = wcsrchr(p, L'\\');
    if (sl) *(sl + 1) = 0;
    wcscat_s(p, L"TaaFsrBridge.log");
    HANDLE h = CreateFileW(p, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    char line[1200];
    int n = snprintf(line, sizeof(line), "[%llu] %s\r\n", (unsigned long long)GetTickCount64(), s);
    DWORD wr = 0; WriteFile(h, line, (DWORD)n, &wr, nullptr);
    CloseHandle(h);
}

static DWORD WINAPI Worker(LPVOID) {
    Bridge::g_stats = (BridgeStats*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(BridgeStats));
    Bridge::SetLogger(LogToFile);
    Sleep(1500); // let OptiScaler finish its own initialization first
    LogToFile("TaaFsrBridge worker starting (pure OptiScaler NGX D3D12 TAA slot takeover, no Feeder)");
    for (int i = 0; i < 100; i++) {
        if (GetModuleHandleW(L"d3d11.dll")) {
            if (Bridge::InstallHooks()) { LogToFile("Bridge hooks installed successfully"); return 0; }
        }
        Sleep(500);
    }
    LogToFile("Bridge hook installation failed");
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hmod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hmod);
        HANDLE h = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
        if (h) CloseHandle(h);
    }
    return TRUE;
}
