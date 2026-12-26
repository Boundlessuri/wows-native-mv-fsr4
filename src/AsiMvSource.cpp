// AsiMvSource.asi - Captures native WG TSS dilated motion vectors (TSS_RESOLVE t3),
// converts them from normalized UV deltas to pixel deltas, and publishes a
// stable R16G16_FLOAT texture pointer through shared memory for the ReShade add-on.
// Loaded via OptiScaler's LoadAsiPlugins so its module is never unloaded at runtime.

#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <psapi.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <mutex>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "psapi.lib")

namespace {

std::wstring ModuleDir() {
    wchar_t path[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s(path, n);
    size_t pos = s.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"." : s.substr(0, pos);
}

std::wstring ExeDirWide() { return ModuleDir(); }

std::wstring LogPathW() { return ExeDirWide() + L"\\AsiMvSource.log"; }
std::wstring IniPathW() { return ExeDirWide() + L"\\native_feed.ini"; }

std::mutex g_logMutex;
void Log(const char* fmt, ...) {
    std::lock_guard<std::mutex> lk(g_logMutex);
    char buf[1024];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    std::wstring p = LogPathW();
    HANDLE h = CreateFileW(p.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    char line[1200];
    int n = snprintf(line, sizeof(line), "[%llu] %s\r\n", (unsigned long long)GetTickCount64(), buf);
    DWORD wr = 0; WriteFile(h, line, static_cast<DWORD>(n), &wr, nullptr);
    CloseHandle(h);
}

float IniFloat(const wchar_t* key, float defVal) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"Feed", key, L"", buf, 64, IniPathW().c_str());
    if (!buf[0]) return defVal;
    return static_cast<float>(wcstod(buf, nullptr));
}

// Shared memory layout shared with the ReShade add-on. Keep identical in both modules.
struct SharedMV {
    volatile LONG64 texPtr;   // ID3D11Texture2D* (owned forever by this .asi)
    volatile LONG width;
    volatile LONG height;
};
const char* kSharedMappingName = "Local\\WoWsNativeMVSharedPtr_v1";

SharedMV* g_sh = nullptr;

// SEH-free inline trampoline (prologue has one E8 rel32 call).
struct CodeW { uint8_t b[256]; int n; };
void cwBytes(CodeW& c, const void* s, int n) { memcpy(c.b + c.n, s, n); c.n += n; }
void cw8(CodeW& c, uint8_t v) { c.b[c.n++] = v; }
void cwU64(CodeW& c, uint64_t v) { memcpy(c.b + c.n, &v, 8); c.n += 8; }

bool PatchCallTramp(uint8_t* fn, void* detour, int steal, int callOff, void** trampOut) {
    if (!fn || fn[callOff] != 0xE8) return false;
    int32_t rel = *reinterpret_cast<int32_t*>(fn + callOff + 1);
    uint64_t callAbs = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(fn + callOff + 5 + rel));
    CodeW c = {};
    cwBytes(c, fn, callOff);
    cw8(c, 0x48); cw8(c, 0xB8); cwU64(c, callAbs); cw8(c, 0xFF); cw8(c, 0xD0);
    if (callOff + 5 < steal) cwBytes(c, fn + callOff + 5, steal - (callOff + 5));
    cw8(c, 0x48); cw8(c, 0xB8); cwU64(c, reinterpret_cast<uint64_t>(fn + steal));
    cw8(c, 0xFF); cw8(c, 0xE0);

    uint8_t* tramp = static_cast<uint8_t*>(VirtualAlloc(nullptr, 512, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) return false;
    memcpy(tramp, c.b, c.n);
    FlushInstructionCache(GetCurrentProcess(), tramp, c.n);

    DWORD op = 0;
    if (!VirtualProtect(fn, steal, PAGE_EXECUTE_READWRITE, &op)) {
        VirtualFree(tramp, 0, MEM_RELEASE); return false;
    }
    uint8_t p[24]; memset(p, 0x90, sizeof(p));
    p[0] = 0x48; p[1] = 0xB8; uint64_t da = reinterpret_cast<uint64_t>(detour); memcpy(p + 2, &da, 8);
    p[10] = 0xFF; p[11] = 0xE0;
    memcpy(fn, p, steal);
    VirtualProtect(fn, steal, op, &op);
    FlushInstructionCache(GetCurrentProcess(), fn, steal);
    *trampOut = tramp;
    return true;
}

typedef void (WINAPI* PFN_DispFn)(ID3D11DeviceContext*, UINT, UINT, UINT);
PFN_DispFn o_DispImm = nullptr;
PFN_DispFn o_DispDef = nullptr;

std::mutex g_mvMutex;
std::mutex g_csMutex;
ID3D11Texture2D* g_stableMv = nullptr; // intentionally never freed while module is loaded
ID3D11UnorderedAccessView* g_stableMvUav = nullptr;
ID3D11ShaderResourceView* g_cachedSrcSrv = nullptr;
ID3D11Texture2D* g_cachedSrcForSrv = nullptr; // raw pointer key only (AddRef held via g_cachedSrcSrv resource)
ID3D11ComputeShader* g_csScale = nullptr;
ID3D11Buffer* g_csCb = nullptr;
ID3D11Device* g_dev = nullptr;
uint64_t g_caps = 0;
thread_local bool t_inCsScale = false;

// TSS_RESOLVE signature (from D3DReflect of post_processing_txaa):
//   CS SRVs: t0 history, t1 currentFrame, t2 dilatedDepth, t3 dilatedMotion (R16G16_FLOAT), t4..t6
//   CS UAVs: u0 outColor, u1 outHistoryCtx
//   CS CBs : b0 PerScreen (16 bytes), b1 PerView (688 bytes)
bool IsTssResolve(ID3D11DeviceContext* c, ID3D11Texture2D** outMv) {
    *outMv = nullptr;
    ID3D11UnorderedAccessView* uv[2] = {};
    c->CSGetUnorderedAccessViews(0, 2, uv);
    bool uOk = (uv[0] != nullptr && uv[1] != nullptr);
    if (uv[0]) uv[0]->Release();
    if (uv[1]) uv[1]->Release();
    if (!uOk) return false;

    ID3D11ShaderResourceView* sv[4] = {};
    c->CSGetShaderResources(0, 4, sv);
    bool sOk = (sv[0] != nullptr && sv[1] != nullptr && sv[2] != nullptr && sv[3] != nullptr);
    for (int i = 0; i < 4; i++) if (sv[i]) sv[i]->Release();
    if (!sOk) return false;

    ID3D11Resource* r = nullptr; sv[3]->GetResource(&r);
    if (!r) return false;
    ID3D11Texture2D* t = nullptr;
    r->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&t));
    r->Release();
    if (!t) return false;
    D3D11_TEXTURE2D_DESC md = {}; t->GetDesc(&md);
    if (md.Format != DXGI_FORMAT_R16G16_FLOAT || md.Width < 1920) { t->Release(); return false; }

    ID3D11Buffer *b0 = nullptr, *b1 = nullptr;
    c->CSGetConstantBuffers(0, 1, &b0);
    c->CSGetConstantBuffers(1, 1, &b1);
    bool cbOk = false;
    if (b0 && b1) {
        D3D11_BUFFER_DESC d0 = {}, d1 = {};
        b0->GetDesc(&d0); b1->GetDesc(&d1);
        cbOk = (d0.ByteWidth == 16 && d1.ByteWidth == 688);
    }
    if (b0) b0->Release();
    if (b1) b1->Release();
    if (!cbOk) { t->Release(); return false; }
    *outMv = t;
    return true;
}

bool SafeIsTss(ID3D11DeviceContext* c, ID3D11Texture2D** outMv) {
    __try { return IsTssResolve(c, outMv); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

ID3D11Texture2D* SafeGetOrCreateStable(ID3D11Texture2D* src, uint32_t w, uint32_t h) {
    __try {
        if (g_stableMv) return g_stableMv;
        ID3D11Device* d = nullptr; src->GetDevice(&d);
        if (!d) return nullptr;
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16G16_FLOAT; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        ID3D11Texture2D* out = nullptr;
        HRESULT hr = d->CreateTexture2D(&td, nullptr, &out);
        if (SUCCEEDED(hr) && out) {
            g_stableMv = out;
            g_dev = d; // addref'd reference kept
            ID3D10Multithread* mt = nullptr;
            if (SUCCEEDED(d->QueryInterface(__uuidof(ID3D10Multithread), reinterpret_cast<void**>(&mt))) && mt) {
                mt->SetMultithreadProtected(TRUE);
                mt->Release();
            }
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {};
            ud.Format = DXGI_FORMAT_R16G16_FLOAT; ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            d->CreateUnorderedAccessView(out, &ud, &g_stableMvUav);
            return out;
        }
        d->Release();
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return nullptr;
}

bool EnsureScaleCS(ID3D11Device* dev) {
    if (g_csScale && g_csCb) return true;
    __try {
        const char* csH =
            "Texture2D<float2> srcT : register(t0); RWTexture2D<float2> dstT : register(u0); "
            "cbuffer CB : register(b0) { float sx; float sy; float p0; float p1; }; "
            "[numthreads(16,16,1)] void main(uint3 id : SV_DispatchThreadID) { "
            "uint w, h; dstT.GetDimensions(w, h); if (id.x >= w || id.y >= h) return; "
            "float2 v = srcT.Load(int3((int)id.x, (int)id.y, 0)).xy * float2(sx, sy); dstT[id.xy] = v; }";
        ID3DBlob* bc = nullptr; ID3DBlob* err = nullptr;
        HRESULT hr = D3DCompile(csH, strlen(csH), "cs", nullptr, nullptr, "main", "cs_5_0",
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &bc, &err);
        if (FAILED(hr)) { if (err) err->Release(); return false; }
        dev->CreateComputeShader(bc->GetBufferPointer(), bc->GetBufferSize(), nullptr, &g_csScale);
        bc->Release();
        D3D11_BUFFER_DESC bd = {}; bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        dev->CreateBuffer(&bd, nullptr, &g_csCb);
        Log("Scale compute shader compiled OK");
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return g_csScale && g_csCb;
}

void RunScaleOnContext(ID3D11DeviceContext* ctx, ID3D11Texture2D* dst, ID3D11Texture2D* src, uint32_t w, uint32_t h) {
    __try {
        ID3D11Device* dev = nullptr; dst->GetDevice(&dev);
        if (!dev) return;
        if (!EnsureScaleCS(dev)) { dev->Release(); return; }

        if (g_cachedSrcForSrv != src) {
            if (g_cachedSrcSrv) { g_cachedSrcSrv->Release(); g_cachedSrcSrv = nullptr; }
            D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
            sd.Format = DXGI_FORMAT_R16G16_FLOAT; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sd.Texture2D.MipLevels = 1; sd.Texture2D.MostDetailedMip = 0;
            dev->CreateShaderResourceView(src, &sd, &g_cachedSrcSrv);
            g_cachedSrcForSrv = src;
        }
        dev->Release();

        if (g_cachedSrcSrv && g_stableMvUav && g_csCb) {
            float sx = IniFloat(L"ScaleX", static_cast<float>(w));
            float sy = IniFloat(L"ScaleY", static_cast<float>(h));
            struct { float a, b, c, d; } cbd = { sx, sy, 0, 0 };
            ctx->UpdateSubresource(g_csCb, 0, nullptr, &cbd, 0, 0);
            ctx->CSSetShader(g_csScale, nullptr, 0);
            ctx->CSSetShaderResources(0, 1, &g_cachedSrcSrv);
            ctx->CSSetUnorderedAccessViews(0, 1, &g_stableMvUav, nullptr);
            ctx->CSSetConstantBuffers(0, 1, &g_csCb);
            ctx->Dispatch((w + 15) / 16, (h + 15) / 16, 1);

            ID3D11UnorderedAccessView* nu = nullptr;
            ctx->CSSetUnorderedAccessViews(0, 1, &nu, nullptr);
            ID3D11ShaderResourceView* ns = nullptr;
            ctx->CSSetShaderResources(0, 1, &ns);
            ctx->CSSetShader(nullptr, nullptr, 0);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void PublishAndScale(ID3D11DeviceContext* ctx, ID3D11Texture2D* mv) {
    ID3D11Texture2D* st = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mvMutex);
        D3D11_TEXTURE2D_DESC md = {}; mv->GetDesc(&md);
        if (md.Width == 0 || md.Height == 0) return;
        st = SafeGetOrCreateStable(mv, md.Width, md.Height);
        if (st && ctx && g_sh) {
            std::lock_guard<std::mutex> csLk(g_csMutex);
            t_inCsScale = true;
            RunScaleOnContext(ctx, st, mv, md.Width, md.Height);
            t_inCsScale = false;
            InterlockedExchange(&g_sh->width, static_cast<LONG>(md.Width));
            InterlockedExchange(&g_sh->height, static_cast<LONG>(md.Height));
            InterlockedExchange64(&g_sh->texPtr, static_cast<LONG64>(reinterpret_cast<uintptr_t>(st)));
        }
    }
}

void WINAPI D_DispImm(ID3D11DeviceContext* c, UINT a, UINT b, UINT d) {
    ID3D11Texture2D* mv = nullptr;
    bool hit = (!t_inCsScale && SafeIsTss(c, &mv));
    if (o_DispImm) o_DispImm(c, a, b, d);
    if (hit && mv) {
        PublishAndScale(c, mv);
        g_caps++;
        if (g_caps <= 3 || g_caps % 600 == 0) Log("Native MV published #%llu", (unsigned long long)g_caps);
        mv->Release();
    }
}

void WINAPI D_DispDef(ID3D11DeviceContext* c, UINT a, UINT b, UINT d) {
    ID3D11Texture2D* mv = nullptr;
    bool hit = (!t_inCsScale && SafeIsTss(c, &mv));
    if (o_DispDef) o_DispDef(c, a, b, d);
    if (hit && mv) {
        PublishAndScale(c, mv);
        g_caps++;
        if (g_caps <= 3 || g_caps % 600 == 0) Log("Native MV published #%llu", (unsigned long long)g_caps);
        mv->Release();
    }
}

// Resolve real immediate & deferred Dispatch implementations at runtime using a
// temporary WARP device (independent of Windows build / d3d11.dll offsets).
bool ResolveDispatchFunctions(uint8_t*& fnImm, uint8_t*& fnDef) {
    fnImm = fnDef = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* imm = nullptr;
    ID3D11DeviceContext* defc = nullptr;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                   nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &imm);
    if (FAILED(hr) || !dev || !imm) return false;
    hr = dev->CreateDeferredContext(0, &defc);
    if (FAILED(hr) || !defc) { imm->Release(); dev->Release(); return false; }

    void** vtI = *reinterpret_cast<void***>(imm);
    void** vtD = *reinterpret_cast<void***>(defc);
    fnImm = reinterpret_cast<uint8_t*>(vtI[41]); // ID3D11DeviceContext::Dispatch = slot 41
    fnDef = reinterpret_cast<uint8_t*>(vtD[41]);

    defc->Release(); imm->Release(); dev->Release();
    return (fnImm != nullptr && fnDef != nullptr);
}

bool InModuleRange(HMODULE mod, const uint8_t* addr) {
    if (!mod || !addr) return false;
    MODULEINFO mi = {};
    if (!GetModuleInformation(GetCurrentProcess(), mod, &mi, sizeof(mi))) return false;
    uintptr_t b = reinterpret_cast<uintptr_t>(mi.lpBaseOfDll);
    uintptr_t e = b + mi.SizeOfImage;
    uintptr_t a = reinterpret_cast<uintptr_t>(addr);
    return (b <= a && a + 14 <= e);
}

bool ExpectedPrologue(const uint8_t* p) {
    return p[0]==0x48 && p[1]==0x83 && p[2]==0xEC && p[3]==0x38 &&
           p[4]==0x4C && p[5]==0x8B && p[6]==0xD1 && p[7]==0xE8 &&
           p[12]==0x84 && p[13]==0xC0;
}

DWORD WINAPI InitWorker(LPVOID) {
    HANDLE hm = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SharedMV), kSharedMappingName);
    if (hm) g_sh = static_cast<SharedMV*>(MapViewOfFile(hm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedMV)));
    Log("AsiMvSource starting (dynamic vtable resolution mode)");

    for (int k = 0; k < 400 && (!o_DispImm || !o_DispDef); k++) {
        HMODULE d3d = GetModuleHandleW(L"d3d11.dll");
        if (d3d) {
            uint8_t *fnI = nullptr, *fnD = nullptr;
            if (ResolveDispatchFunctions(fnI, fnD)) {
                bool valid = InModuleRange(d3d, fnI) && InModuleRange(d3d, fnD) &&
                             ExpectedPrologue(fnI) && ExpectedPrologue(fnD);
                Log("Resolved Dispatch entries: imm=%p def=%p validPrologue=%d", fnI, fnD, (int)valid);
                if (valid) {
                    void* trampI = nullptr; void* trampD = nullptr;
                    bool bI = PatchCallTramp(fnI, reinterpret_cast<void*>(&D_DispImm), 14, 7, &trampI);
                    o_DispImm = bI ? static_cast<PFN_DispFn>(trampI) : nullptr;
                    if (fnD == fnI) {
                        o_DispDef = o_DispImm; o_DispImm = static_cast<PFN_DispFn>(trampI);
                        if (!bI) o_DispDef = nullptr;
                    } else {
                        bool bD = PatchCallTramp(fnD, reinterpret_cast<void*>(&D_DispDef), 14, 7, &trampD);
                        o_DispDef = bD ? static_cast<PFN_DispFn>(trampD) : nullptr;
                    }
                    if (o_DispImm && o_DispDef) {
                        Log("Dispatch hooks installed OK (trampI=%p trampD=%p)", trampI, trampD);
                        break;
                    }
                }
            }
        }
        Sleep(500);
    }
    if (!o_DispImm || !o_DispDef) Log("ERROR: failed to install Dispatch hooks");
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hmod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hmod);
        HANDLE h = CreateThread(nullptr, 0, InitWorker, nullptr, 0, nullptr);
        if (h) CloseHandle(h);
    }
    return TRUE;
}
