// aaa_native_mv.addon64 (build target name can be any *.addon64 placed in ReShade folder)
// Official ReShade C++ API add-on: copies the native MV texture published by
// AsiMvSource.asi into ReShade's DLSS5_MV texture right after DLSS5_Feed technique
// has rendered, before DLSS5-Feeder passes it to NGX.
// Contains NO inline hooks and creates NO threads (safe across ReShade unload cycles).

#include <windows.h>
#include <d3d11.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <reshade.hpp>

#pragma comment(lib, "kernel32.lib")

extern "C" {
__declspec(dllexport) const char NAME[] = "Native WG TSS MV Feeder";
__declspec(dllexport) const char DESCRIPTION[] = "Feeds native WG TSS motion vectors into DLSS5_Feed for OptiScaler";
}

namespace {

// Must match SharedMV in AsiMvSource.cpp.
struct SharedMV { volatile LONG64 texPtr; volatile LONG width; volatile LONG height; };
const char* kSharedMappingName = "Local\\WoWsNativeMVSharedPtr_v1";

SharedMV* g_sh = nullptr;
std::mutex g_logMutex;

std::string LogFilePath() {
    char p[MAX_PATH] = {};
    DWORD n = GetModuleFileNameA(nullptr, p, MAX_PATH);
    std::string s(p, n);
    size_t pos = s.find_last_of("\\/");
    std::string dir = (pos == std::string::npos) ? "." : s.substr(0, pos);
    return dir + "\\RsNativeMv.log";
}

void Log(const char* fmt, ...) {
    std::lock_guard<std::mutex> lk(g_logMutex);
    char buf[1024];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    std::string path = LogFilePath();
    HANDLE h = CreateFileA(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    char line[1200];
    int n = snprintf(line, sizeof(line), "[%llu] %s\r\n", (unsigned long long)GetTickCount64(), buf);
    DWORD wr = 0; WriteFile(h, line, static_cast<DWORD>(n), &wr, nullptr);
    CloseHandle(h);
}

void EnsureSharedMapping() {
    if (g_sh) return;
    HANDLE hm = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SharedMV), kSharedMappingName);
    if (hm) g_sh = static_cast<SharedMV*>(MapViewOfFile(hm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedMV)));
}

// Cache only the runtime and variable descriptor; always re-resolve the underlying
// resource every frame so ResizeBuffers / effect reload never leaves a stale handle.
reshade::api::effect_runtime* g_varRuntime = nullptr;
reshade::api::effect_texture_variable g_mvVar = { 0 };
uint64_t g_copies = 0;
uint64_t g_skips = 0;

void FindDlssMvCb(reshade::api::effect_runtime* rt, reshade::api::effect_texture_variable var, void* user_data) {
    if (rt != g_varRuntime) return;
    char name[128] = {};
    rt->get_texture_variable_name(var, name);
    if (strcmp(name, "DLSS5_MV") != 0) return;
    char eff[256] = {}; size_t sz = sizeof(eff);
    rt->get_texture_variable_effect_name(var, eff, &sz);
    if (strstr(eff, "DLSS5_Feed") == nullptr) return;
    *static_cast<reshade::api::effect_texture_variable*>(user_data) = var;
}

reshade::api::resource ResolveDlssMvResource(reshade::api::effect_runtime* runtime) {
    if (runtime != g_varRuntime) {
        g_varRuntime = runtime;
        g_mvVar = reshade::api::effect_texture_variable{ 0 };
    }
    if (g_mvVar.handle == 0) {
        runtime->enumerate_texture_variables(nullptr, FindDlssMvCb, &g_mvVar);
        if (g_mvVar.handle == 0) runtime->enumerate_texture_variables("DLSS5_Feed.fx", FindDlssMvCb, &g_mvVar);
        if (g_mvVar.handle != 0) Log("Located DLSS5_MV texture variable (runtime=%p)", runtime);
    }
    if (g_mvVar.handle == 0) return reshade::api::resource{ 0 };
    reshade::api::resource_view srv = { 0 }, srvSrgb = { 0 };
    runtime->get_texture_binding(g_mvVar, &srv, &srvSrgb);
    if (srv.handle == 0) return reshade::api::resource{ 0 };
    reshade::api::device* dev = runtime->get_device();
    if (!dev) return reshade::api::resource{ 0 };
    return dev->get_resource_from_view(srv);
}

void SafeCopyValidated(reshade::api::command_list* cmd_list, reshade::api::device* dev,
                       reshade::api::resource dstRes, uint64_t srcPtr, uint32_t srcW, uint32_t srcH) {
    __try {
        if (dstRes.handle == 0 || srcPtr == 0) return;
        reshade::api::resource srcRes{ srcPtr };
        reshade::api::resource_desc dd = dev->get_resource_desc(dstRes);
        reshade::api::resource_desc sd = dev->get_resource_desc(srcRes);
        if (dd.type != reshade::api::resource_type::texture_2d || sd.type != reshade::api::resource_type::texture_2d) return;
        bool dFmtOk = (dd.texture.format == reshade::api::format::r16g16_float || dd.texture.format == reshade::api::format::r16g16_typeless);
        bool sFmtOk = (sd.texture.format == reshade::api::format::r16g16_float || sd.texture.format == reshade::api::format::r16g16_typeless);
        if (!dFmtOk || !sFmtOk) {
            g_skips++;
            return;
        }
        if (dd.texture.width != srcW || dd.texture.height != srcH || sd.texture.width != srcW || sd.texture.height != srcH) {
            if (++g_skips % 120 == 1) Log("Skip copy: size mismatch dst=%ux%u srcDesc=%ux%u shared=%ux%u", dd.texture.width, dd.texture.height, sd.texture.width, sd.texture.height, srcW, srcH);
            return;
        }
        reshade::api::resource_usage sOld = reshade::api::resource_usage::shader_resource_non_pixel;
        reshade::api::resource_usage sNew = reshade::api::resource_usage::copy_source;
        reshade::api::resource_usage dOld = reshade::api::resource_usage::shader_resource_non_pixel;
        reshade::api::resource_usage dNew = reshade::api::resource_usage::copy_dest;
        cmd_list->barrier(srcRes, sOld, sNew);
        cmd_list->barrier(dstRes, dOld, dNew);
        cmd_list->copy_resource(srcRes, dstRes);
        cmd_list->barrier(srcRes, sNew, sOld);
        cmd_list->barrier(dstRes, dNew, dOld);
        g_copies++;
        if (g_copies <= 5 || g_copies % 300 == 0) Log("Copied native MV -> DLSS5_MV #%llu (%ux%u)", (unsigned long long)g_copies, srcW, srcH);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("SEH in copy_resource (protected)");
    }
}

void on_render_technique(reshade::api::effect_runtime* runtime, reshade::api::effect_technique technique,
                         reshade::api::command_list* cmd_list, reshade::api::resource_view, reshade::api::resource_view) {
    char tname[64] = {};
    runtime->get_technique_name(technique, tname);
    if (strcmp(tname, "DLSS5_Feed") != 0) return;

    EnsureSharedMapping();
    if (!g_sh || !cmd_list) return;
    LONG64 srcP = InterlockedCompareExchange64(&g_sh->texPtr, 0, 0);
    uint32_t w = static_cast<uint32_t>(InterlockedCompareExchange(&g_sh->width, 0, 0));
    uint32_t h = static_cast<uint32_t>(InterlockedCompareExchange(&g_sh->height, 0, 0));
    if (srcP == 0 || w == 0 || h == 0) return;

    reshade::api::resource dstRes = ResolveDlssMvResource(runtime);
    if (dstRes.handle == 0) return;
    reshade::api::device* dev = runtime->get_device();
    if (!dev) return;
    SafeCopyValidated(cmd_list, dev, dstRes, static_cast<uint64_t>(srcP), w, h);
}

HMODULE g_selfHmod = nullptr;

} // namespace

BOOL APIENTRY DllMain(HMODULE hmod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_selfHmod = hmod;
        DisableThreadLibraryCalls(hmod);
        EnsureSharedMapping();
        bool ok = reshade::register_addon(hmod, nullptr);
        reshade::register_event<reshade::addon_event::reshade_render_technique>(on_render_technique);
        Log("Native WG TSS MV add-on loaded (register_addon=%d)", (int)ok);
    } else if (reason == DLL_PROCESS_DETACH) {
        reshade::unregister_event<reshade::addon_event::reshade_render_technique>(on_render_technique);
        reshade::unregister_addon(static_cast<void*>(g_selfHmod), nullptr);
    }
    return TRUE;
}
