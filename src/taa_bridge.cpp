#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <mutex>
#include "ngx_abi.h"
#include "dev_hooks.h"
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "user32.lib")

namespace Uni {
static const char* csPrepH = "Texture2D<float4> colSrc : register(t0); RWTexture2D<float4> colDst : register(u0); [numthreads(16,16,1)] void main(uint3 id : SV_DispatchThreadID) { uint w, h; colDst.GetDimensions(w, h); if (id.x >= w || id.y >= h) return; float3 c = colSrc.Load(int3((int)id.x, (int)id.y, 0)).rgb; colDst[id.xy] = float4(pow(max(c, 0.0), 1.0/2.2), 1.0); }";
static const char* csResH = "Texture2D<float4> src : register(t0); SamplerState linS : register(s0); RWTexture2D<float4> dst : register(u0); [numthreads(16,16,1)] void main(uint3 id : SV_DispatchThreadID) { uint w, h; dst.GetDimensions(w, h); if (id.x >= w || id.y >= h) return; float2 uv = (float2(id.xy) + 0.5) / float2(w, h); dst[id.xy] = src.SampleLevel(linS, uv, 0); }";
static const char* csWriteH = "Texture2D<float4> srcTex : register(t0); RWTexture2D<float4> dstTex : register(u0); [numthreads(16,16,1)] void main(uint3 id : SV_DispatchThreadID) { uint w, h; dstTex.GetDimensions(w, h); if (id.x >= w || id.y >= h) return; float3 c = srcTex.Load(int3((int)id.x, (int)id.y, 0)).rgb; dstTex[id.xy] = float4(pow(max(c, 0.0), 2.2), 1.0); }";

typedef void (WINAPI *PFN_Disp)(ID3D11DeviceContext*, UINT, UINT, UINT);
static PFN_Disp o_DispImm = nullptr, o_DispDef = nullptr;

typedef int (WINAPI *PFN_Init)(unsigned long long, const wchar_t*, ID3D12Device*, const void*, int);
typedef int (WINAPI *PFN_GetP)(NVSDK_NGX_Parameter**);
typedef int (WINAPI *PFN_Cre)(ID3D12GraphicsCommandList*, int, NVSDK_NGX_Parameter*, NVSDK_NGX_Handle**);
typedef int (WINAPI *PFN_Eval)(ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle*, NVSDK_NGX_Parameter*, void*);
typedef int (WINAPI *PFN_Rel)(NVSDK_NGX_Handle*);
static PFN_Init fnInit = nullptr; static PFN_GetP fnGetP = nullptr; static PFN_Cre fnCre = nullptr; static PFN_Eval fnEval = nullptr; static PFN_Rel fnRel = nullptr;

// Cached INI values refreshed every 300ms on background thread (zero file I/O on render thread)
static volatile float c_rsEn = 0.0f, c_rsPct = 75.0f, c_colorSrc = 0.0f, c_mvMulX = 1.0f, c_mvMulY = 1.0f, c_jx = 0.0f, c_jy = 0.0f;
static volatile LONG c_pqAA = 5, c_flAA = 72, c_pqUp = 2, c_flUp = 74;
static volatile LONG c_panelLink = 1, c_optRatioEn = 0;
static volatile float c_optRatio = 1.333333f;
static volatile LONG c_optModel = 3;

static std::mutex g_lm;
static void Log(const char* fmt, ...) {
    std::lock_guard<std::mutex> lk(g_lm);
    char b[900]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof(b), fmt, ap); va_end(ap);
    wchar_t p[MAX_PATH] = {}; GetModuleFileNameW(nullptr, p, MAX_PATH);
    wchar_t* s = wcsrchr(p, L'\\'); if (s) *(s + 1) = 0; wcscat_s(p, L"UnifiedFsrBridge.log");
    HANDLE h = CreateFileW(p, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    char l[1050]; int n = snprintf(l, sizeof(l), "[%llu] %s\r\n", (unsigned long long)GetTickCount64(), b);
    DWORD w; WriteFile(h, l, n, &w, nullptr); CloseHandle(h);
}
static float ReadIniF(const char* k, float defv) {
    char p[MAX_PATH] = {}; GetModuleFileNameA(nullptr, p, MAX_PATH);
    char* s = strrchr(p, '\\'); if (s) *(s + 1) = 0;
    char q[MAX_PATH]; snprintf(q, sizeof(q), "%supscale_bridge.ini", p);
    char b[64] = {}; GetPrivateProfileStringA("Upscale", k, "", b, 64, q);
    return b[0] ? (float)atof(b) : defv;
}

static char* SkipIniSep(char* p) { while (*p && (*p == ' ' || *p == '=' || *p == 9)) ++p; return p; }
static void ReadOptiPanelIni() {
    static bool s_loggedOpen = false;
    char p[MAX_PATH] = {}; GetModuleFileNameA(nullptr, p, MAX_PATH);
    char* sl = strrchr(p, 92); if (sl) *(sl + 1) = 0;
    char full[MAX_PATH]; snprintf(full, sizeof(full), "%sOptiScaler.ini", p);
    HANDLE h = CreateFileA(full, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD sz = GetFileSize(h, nullptr);
    if (sz == INVALID_FILE_SIZE || sz < 16) { CloseHandle(h); return; }
    DWORD start = (sz > 65536) ? (sz - 65536) : 0;
    char* buf = (char*)malloc(65537); if (!buf) { CloseHandle(h); return; }
    DWORD rd = 0;
    if (SetFilePointer(h, (LONG)start, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER && ReadFile(h, buf, sz - start, &rd, nullptr)) {
        buf[rd] = 0;
        auto findVal = [&](const char* key) -> char* {
            char* q = buf; size_t kl = strlen(key);
            while ((q = strstr(q, key)) != nullptr) { if (q == buf || q[-1] == 10 || q[-1] == 13) return q + kl; q += kl; }
            return nullptr;
        };
        char* pos = findVal("UpscaleRatioOverrideEnabled");
        if (pos) { char* v = SkipIniSep(pos); c_optRatioEn = (strncmp(v, "true", 4) == 0 || strncmp(v, "True", 4) == 0 || strncmp(v, "1", 1) == 0) ? 1 : 0; }
        pos = findVal("UpscaleRatioOverrideValue"); if (pos) { float v = (float)atof(SkipIniSep(pos)); if (v >= 0.5f && v <= 8.0f) c_optRatio = v; }
        pos = findVal("Fsr4Model"); if (pos) { c_optModel = (LONG)atof(SkipIniSep(pos)); }
        if (!s_loggedOpen) { s_loggedOpen = true; Log("OptiPanelIni read OK: en=%d ratio=%.3f model=%d", (int)c_optRatioEn, (double)c_optRatio, (int)c_optModel); }
    }
    free(buf); CloseHandle(h);
}
static uint32_t g_dispW = 2560, g_dispH = 1440;
static BOOL CALLBACK FindMainWin(HWND h, LPARAM l) {
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(h)) { RECT r; if (GetClientRect(h, &r) && r.right > 400 && r.bottom > 300) { *(RECT*)l = r; return FALSE; } }
    return TRUE;
}
static void QueryDisplaySize() {
    RECT r = {}; EnumWindows(FindMainWin, (LPARAM)&r);
    if (r.right > 0 && r.bottom > 0) { g_dispW = r.right; g_dispH = r.bottom; }
}

static uint32_t rs_baseW = 0, rs_baseH = 0;
static volatile LONG g_bridgeAllocCnt = 0, g_rsTexCnt = 0, g_rsVpCnt = 0;

static bool EffectiveCustomScalePct(float* outPct) {
    if (c_panelLink && c_optRatioEn && c_optRatio > 1.001f) {
        float pct = 75.0f * (1.333333f / c_optRatio); // map 1.333->75%, 1.5->66.7%, 2.0->50%
        if (pct >= 30.0f && pct < 74.5f) { *outPct = pct; return true; }
        return false; // at >=1.33 ratio leave native 75% (or FSR1 off) sizes untouched
    }
    if (c_rsEn > 0.5f) { *outPct = c_rsPct; return true; }
    return false;
}
static bool CTFilterCb(const D3D11_TEXTURE2D_DESC* pd, D3D11_TEXTURE2D_DESC* out) {
    if (g_bridgeAllocCnt > 0 || !pd || rs_baseW == 0 || pd->SampleDesc.Count != 1) return false;
    if (pd->Width != rs_baseW || pd->Height != rs_baseH) return false;
    float pct = 75.0f;
    if (!EffectiveCustomScalePct(&pct)) return false;
    uint32_t nw = ((uint32_t)(g_dispW * pct / 100.0f)) & ~7u;
    uint32_t nh = ((uint32_t)(g_dispH * pct / 100.0f)) & ~7u;
    if (nw < 320 || nh < 180 || nw == pd->Width) return false;
    *out = *pd; out->Width = nw; out->Height = nh;
    InterlockedIncrement(&g_rsTexCnt);
    return true;
}
static bool VPFilterCb(UINT n, const D3D11_VIEWPORT* in, D3D11_VIEWPORT* out) {
    if (rs_baseW == 0 || !in || !out) return false;
    float pct = 75.0f;
    if (!EffectiveCustomScalePct(&pct)) return false;
    uint32_t nw = ((uint32_t)(g_dispW * pct / 100.0f)) & ~7u;
    uint32_t nh = ((uint32_t)(g_dispH * pct / 100.0f)) & ~7u;
    bool any = false;
    for (UINT i = 0; i < n; i++) {
        if (fabs(in[i].Width - (float)rs_baseW) < 2.0f && fabs(in[i].Height - (float)rs_baseH) < 2.0f) {
            out[i].Width = (float)nw; out[i].Height = (float)nh; any = true;
        }
    }
    if (any) InterlockedIncrement(&g_rsVpCnt);
    return any;
}

static const int NS = 4, RING = 64;
struct Slot {
    ID3D11Texture2D *c11 = nullptr, *m11 = nullptr, *d11 = nullptr, *o11 = nullptr;
    ID3D11UnorderedAccessView *c11u = nullptr, *m11u = nullptr, *d11u = nullptr, *o11u = nullptr;
    ID3D11ShaderResourceView *o11s = nullptr;
    ID3D12Resource *c12 = nullptr, *m12 = nullptr, *d12 = nullptr, *o12 = nullptr;
};
static Slot S[NS];
static ID3D11Device* g_dev11 = nullptr;
static ID3D12Device* g_d12 = nullptr;
static ID3D12CommandQueue* g_q12 = nullptr;
static ID3D11Fence *f11In = nullptr, *f11Out = nullptr;
static ID3D12Fence *f12In = nullptr, *f12Out = nullptr, *fRec = nullptr;
static ID3D12Resource *fCol = nullptr, *fMv = nullptr, *fDep = nullptr, *fOut = nullptr;
static NVSDK_NGX_Handle* g_h = nullptr;
static NVSDK_NGX_Parameter* g_pe[NS] = {};
static ID3D11ComputeShader *g_csPrep = nullptr, *g_csWrite = nullptr, *g_csRes = nullptr;
static ID3D11SamplerState* g_linSamp = nullptr;
static ID3D11ShaderResourceView* g_mvKeep = nullptr; static ID3D11ShaderResourceView* g_depKeep = nullptr;
static volatile LONG g_mvKeepReady = 0;
static ID3D11ShaderResourceView* g_t1Srv[NS] = {};
static ID3D11Texture2D* g_t1Key[NS] = {};

static ID3D12CommandAllocator* g_al[RING] = {};
static ID3D12GraphicsCommandList* g_cl[RING] = {};
static UINT64 g_afv[RING] = {};
static UINT64 g_recSeq = 0, g_seq = 0;
static int g_ringI = 0;

static int s_mode = -1; // 0 = AA into linear u0, 2 = FSR4 Upscaling into EASU u0
static uint32_t iW = 0, iH = 0, oW = 0, oH = 0;
static int s_cfgPq = -1, s_cfgFlags = -1;
static bool s_ngxInited = false, s_coreBuilt = false;
static volatile LONG g_twLog = 0, g_thLog = 0; static volatile LONG g_resetN = 3, g_tssN = 0, g_upN = 0, g_aaN = 0, g_err = 0, g_fb = 0, g_lastSl = 0, g_mvReady = 0, g_taaSmall = 0;
static std::mutex g_im;
static thread_local bool t_busy = false;

static void Tr(ID3D12GraphicsCommandList* cl, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    if (a == b) return;
    D3D12_RESOURCE_BARRIER x = {}; x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition.pResource = r; x.Transition.StateBefore = a; x.Transition.StateAfter = b; x.Transition.Subresource = 0xFFFFFFFF;
    cl->ResourceBarrier(1, &x);
}
static void Cp12(ID3D12GraphicsCommandList* cl, ID3D12Resource* d, ID3D12Resource* s) {
    D3D12_TEXTURE_COPY_LOCATION dl = {}; dl.pResource = d; dl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION sl = {}; sl.pResource = s; sl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    cl->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
}
static bool MkSh11(ID3D11Device* d, UINT w, UINT h, DXGI_FORMAT f, ID3D11Texture2D** t, ID3D11UnorderedAccessView** u, ID3D11ShaderResourceView** s) {
    InterlockedIncrement(&g_bridgeAllocCnt);
    D3D11_TEXTURE2D_DESC td = {}; td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = f; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    bool ok = SUCCEEDED(d->CreateTexture2D(&td, nullptr, t)) && *t != nullptr;
    InterlockedDecrement(&g_bridgeAllocCnt);
    if (!ok) return false;
    InterlockedIncrement(&g_bridgeAllocCnt);
    if (u) { D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {}; ud.Format = f; ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D; if (FAILED(d->CreateUnorderedAccessView(*t, &ud, u))) ok = false; }
    if (s) { D3D11_SHADER_RESOURCE_VIEW_DESC sd = {}; sd.Format = f; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1; if (FAILED(d->CreateShaderResourceView(*t, &sd, s))) ok = false; }
    InterlockedDecrement(&g_bridgeAllocCnt);
    return ok;
}
static bool OpSh12(ID3D11Texture2D* t, ID3D12Resource** r) {
    IDXGIResource1* ri = nullptr;
    if (FAILED(t->QueryInterface(__uuidof(IDXGIResource1), (void**)&ri))) return false;
    HANDLE hh = nullptr; ri->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &hh); ri->Release();
    return hh && SUCCEEDED(g_d12->OpenSharedHandle(hh, __uuidof(ID3D12Resource), (void**)r)) && *r != nullptr;
}
static bool MkP12(DXGI_FORMAT f, D3D12_RESOURCE_FLAGS fl, D3D12_RESOURCE_STATES st, UINT w, UINT h, ID3D12Resource** r) {
    D3D12_RESOURCE_DESC rd = {}; rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = w; rd.Height = h; rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.Format = f; rd.SampleDesc.Count = 1; rd.Flags = fl;
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    return SUCCEEDED(g_d12->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, __uuidof(ID3D12Resource), (void**)r)) && *r != nullptr;
}

static void DrainCoreQueue() {
    if (!g_q12 || !fRec) return;
    UINT64 v = ++g_recSeq;
    g_q12->Signal(fRec, v);
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    fRec->SetEventOnCompletion(v, ev); WaitForSingleObject(ev, 8000); CloseHandle(ev);
}
static void ReleaseModeResources() {
    if (g_h && fnRel) fnRel(g_h);
    g_h = nullptr;
    for (int i = 0; i < NS; i++) {
        g_pe[i] = nullptr;
        if (g_t1Srv[i]) { g_t1Srv[i]->Release(); g_t1Srv[i] = nullptr; }
        g_t1Key[i] = nullptr;
        if (S[i].c11u) { S[i].c11u->Release(); S[i].c11u = nullptr; }
        if (S[i].m11u) { S[i].m11u->Release(); S[i].m11u = nullptr; }
        if (S[i].d11u) { S[i].d11u->Release(); S[i].d11u = nullptr; }
        if (S[i].o11u) { S[i].o11u->Release(); S[i].o11u = nullptr; }
        if (S[i].o11s) { S[i].o11s->Release(); S[i].o11s = nullptr; }
        if (S[i].c11) { S[i].c11->Release(); S[i].c11 = nullptr; }
        if (S[i].m11) { S[i].m11->Release(); S[i].m11 = nullptr; }
        if (S[i].d11) { S[i].d11->Release(); S[i].d11 = nullptr; }
        if (S[i].o11) { S[i].o11->Release(); S[i].o11 = nullptr; }
        if (S[i].c12) { S[i].c12->Release(); S[i].c12 = nullptr; }
        if (S[i].m12) { S[i].m12->Release(); S[i].m12 = nullptr; }
        if (S[i].d12) { S[i].d12->Release(); S[i].d12 = nullptr; }
        if (S[i].o12) { S[i].o12->Release(); S[i].o12 = nullptr; }
    }
    if (fCol) { fCol->Release(); fCol = nullptr; }
    if (fMv) { fMv->Release(); fMv = nullptr; }
    if (fDep) { fDep->Release(); fDep = nullptr; }
    if (fOut) { fOut->Release(); fOut = nullptr; }
}

static bool BuildCore(ID3D11DeviceContext* ctx) {
    if (s_coreBuilt) return true;
    std::lock_guard<std::mutex> lk(g_im);
    if (s_coreBuilt) return true;
    ID3D11Device* dev = nullptr; ctx->GetDevice(&dev); if (!dev) return false;
    QueryDisplaySize();
    if (rs_baseW == 0) { rs_baseW = (g_dispW * 75u) / 100u; rs_baseH = (g_dispH * 75u) / 100u; }
    g_dev11 = dev;
    ID3DBlob *b1 = nullptr, *b2 = nullptr;
    if (FAILED(D3DCompile(csPrepH, strlen(csPrepH), "p", nullptr, nullptr, "main", "cs_5_0", 0, 0, &b1, nullptr))) return false;
    if (FAILED(D3DCompile(csWriteH, strlen(csWriteH), "w", nullptr, nullptr, "main", "cs_5_0", 0, 0, &b2, nullptr))) return false;
    dev->CreateComputeShader(b1->GetBufferPointer(), b1->GetBufferSize(), nullptr, &g_csPrep); b1->Release();
    dev->CreateComputeShader(b2->GetBufferPointer(), b2->GetBufferSize(), nullptr, &g_csWrite); b2->Release();
    if (!g_csPrep || !g_csWrite) return false;
    ID3DBlob* br = nullptr; D3DCompile(csResH, strlen(csResH), "r", nullptr, nullptr, "main", "cs_5_0", 0, 0, &br, nullptr);
    if (!br) return false; dev->CreateComputeShader(br->GetBufferPointer(), br->GetBufferSize(), nullptr, &g_csRes); br->Release();
    D3D11_SAMPLER_DESC sd = {}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP; sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP; sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    dev->CreateSamplerState(&sd, &g_linSamp);
    if (!g_csRes || !g_linSamp) return false;

    IDXGIDevice1* dd = nullptr; IDXGIAdapter* ad = nullptr;
    if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice1), (void**)&dd))) { dd->GetAdapter(&ad); dd->Release(); }
    if (!ad || FAILED(D3D12CreateDevice(ad, D3D_FEATURE_LEVEL_12_0, __uuidof(ID3D12Device), (void**)&g_d12))) { if (ad) ad->Release(); return false; }
    D3D12_COMMAND_QUEUE_DESC qd = {}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    g_d12->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void**)&g_q12); ad->Release();
    for (int i = 0; i < RING; i++) {
        if (FAILED(g_d12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&g_al[i]))) return false;
        if (FAILED(g_d12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_al[i], nullptr, __uuidof(ID3D12GraphicsCommandList), (void**)&g_cl[i]))) return false;
        g_cl[i]->Close();
    }
    g_d12->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&fRec);
    ID3D11Device5* d5 = nullptr;
    if (SUCCEEDED(dev->QueryInterface(__uuidof(ID3D11Device5), (void**)&d5))) {
        d5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, __uuidof(ID3D11Fence), (void**)&f11In);
        d5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, __uuidof(ID3D11Fence), (void**)&f11Out); d5->Release();
    }
    if (!f11In || !f11Out) return false;
    HANDLE h1 = nullptr, h2 = nullptr;
    f11In->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &h1);
    f11Out->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &h2);
    if (FAILED(g_d12->OpenSharedHandle(h1, __uuidof(ID3D12Fence), (void**)&f12In))) return false;
    if (FAILED(g_d12->OpenSharedHandle(h2, __uuidof(ID3D12Fence), (void**)&f12Out))) return false;

    HMODULE opti = nullptr; HMODULE mD = GetModuleHandleW(L"dxgi.dll");
    if (mD && GetProcAddress(mD, "NVSDK_NGX_D3D12_Init")) opti = mD;
    if (!opti) { HMODULE mO = GetModuleHandleW(L"OptiScaler.dll"); if (mO && GetProcAddress(mO, "NVSDK_NGX_D3D12_Init")) opti = mO; }
    if (!opti) return false;
    fnInit = (PFN_Init)GetProcAddress(opti, "NVSDK_NGX_D3D12_Init");
    fnGetP = (PFN_GetP)GetProcAddress(opti, "NVSDK_NGX_D3D12_GetParameters");
    fnCre = (PFN_Cre)GetProcAddress(opti, "NVSDK_NGX_D3D12_CreateFeature");
    fnEval = (PFN_Eval)GetProcAddress(opti, "NVSDK_NGX_D3D12_EvaluateFeature");
    fnRel = (PFN_Rel)GetProcAddress(opti, "NVSDK_NGX_D3D12_ReleaseFeature");
    if (!fnInit || !fnGetP || !fnCre || !fnEval) return false;
    if (!s_ngxInited) {
        wchar_t dp[MAX_PATH] = {}; GetModuleFileNameW(nullptr, dp, MAX_PATH);
        wchar_t* sl = wcsrchr(dp, L'\\'); if (sl) *(sl + 1) = 0;
        fnInit(0x1337ULL, dp, g_d12, nullptr, 15);
        s_ngxInited = true;
    }
    s_coreBuilt = true;
    Log("Core initialized disp=%ux%u rsBase=%ux%u", g_dispW, g_dispH, rs_baseW, rs_baseH);
    return true;
}

static bool CreateFeatureNow(int pq, int flags) {
    __try {
        if (g_h && fnRel) { fnRel(g_h); g_h = nullptr; }
        NVSDK_NGX_Parameter* pc = nullptr;
        if (fnGetP(&pc) != NGX_RESULT_SUCCESS || !pc) return false;
        pc->Set("Width", (unsigned int)iW); pc->Set("Height", (unsigned int)iH);
        pc->Set("OutWidth", (unsigned int)oW); pc->Set("OutHeight", (unsigned int)oH);
        pc->Set("PerfQualityValue", pq); pc->Set("DLSS.Feature.Create.Flags", flags);
        pc->Set("DLSS.Render.Subrect.Dimensions.Width", (unsigned int)iW);
        pc->Set("DLSS.Render.Subrect.Dimensions.Height", (unsigned int)iH);
        ID3D12CommandAllocator* al = nullptr; ID3D12GraphicsCommandList* cl = nullptr;
        g_d12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&al);
        g_d12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, al, nullptr, __uuidof(ID3D12GraphicsCommandList), (void**)&cl);
        cl->Close(); al->Reset(); cl->Reset(al, nullptr);
        NVSDK_NGX_Handle* h = nullptr; int cr = fnCre(cl, 1, pc, &h); HRESULT cc = cl->Close();
        ID3D12CommandList* ls[1] = { cl }; g_q12->ExecuteCommandLists(1, ls);
        ID3D12Fence* ft = nullptr; g_d12->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&ft);
        HANDLE hev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        g_q12->Signal(ft, 1); ft->SetEventOnCompletion(1, hev); WaitForSingleObject(hev, 15000); CloseHandle(hev);
        Log("CreateFeature mode=%s %ux%u -> %ux%u pq=%d flags=%d cr=%d handle=%p", s_mode == 0 ? "AA" : "Upscale", iW, iH, oW, oH, pq, flags, cr, (unsigned)cc, h);
        if (!h || cr != NGX_RESULT_SUCCESS) return false;
        g_h = h; InterlockedExchange(&g_resetN, 3);
        for (int i = 0; i < NS; i++) { g_pe[i] = nullptr; fnGetP(&g_pe[i]); }
        s_cfgPq = pq; s_cfgFlags = flags;
        return g_pe[0] != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("SEH CreateFeatureNow"); return false; }
}

static bool EnsureMode(int mode, UINT inW, UINT inH, UINT outW, UINT outH) {
    std::lock_guard<std::mutex> lk(g_im);
    int pq = (int)(mode == 0 ? c_pqAA : c_pqUp);
    int flags = (int)(mode == 0 ? c_flAA : c_flUp);
    if (s_mode == mode && iW == inW && iH == inH && oW == outW && oH == outH && g_h && pq == s_cfgPq && flags == s_cfgFlags) return true;
    DrainCoreQueue();
    ReleaseModeResources();
    iW = inW; iH = inH; oW = outW; oH = outH; s_mode = mode;
    bool ok = true;
    for (int i = 0; i < NS; i++) {
        Slot& s = S[i];
        if (!MkSh11(g_dev11, iW, iH, DXGI_FORMAT_R8G8B8A8_UNORM, &s.c11, &s.c11u, nullptr)) ok = false;
        if (!MkSh11(g_dev11, iW, iH, DXGI_FORMAT_R16G16_FLOAT, &s.m11, &s.m11u, nullptr)) ok = false;
        if (!MkSh11(g_dev11, iW, iH, DXGI_FORMAT_R32_FLOAT, &s.d11, &s.d11u, nullptr)) ok = false;
        if (!MkSh11(g_dev11, oW, oH, DXGI_FORMAT_R8G8B8A8_UNORM, &s.o11, &s.o11u, &s.o11s)) ok = false;
        if (!ok || !OpSh12(s.c11, &s.c12) || !OpSh12(s.m11, &s.m12) || !OpSh12(s.d11, &s.d12) || !OpSh12(s.o11, &s.o12)) ok = false;
    }
    if (!ok || !MkP12(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, iW, iH, &fCol) ||
        !MkP12(DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, iW, iH, &fMv) ||
        !MkP12(DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, iW, iH, &fDep) ||
        !MkP12(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, oW, oH, &fOut)) {
        Log("EnsureMode alloc failed"); return false;
    }
    return CreateFeatureNow(pq, flags);
}

static bool RunEvalRecordPOD(ID3D12GraphicsCommandList* cl, int ri) {
    __try {
        Tr(cl, S[ri % NS].c12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Tr(cl, S[ri % NS].m12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Tr(cl, S[ri % NS].d12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Tr(cl, S[ri % NS].o12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        Tr(cl, fCol, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        Tr(cl, fMv, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        Tr(cl, fDep, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        Tr(cl, fOut, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
        Cp12(cl, fCol, S[ri % NS].c12); Cp12(cl, fMv, S[ri % NS].m12); Cp12(cl, fDep, S[ri % NS].d12);
        Tr(cl, S[ri % NS].c12, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        Tr(cl, S[ri % NS].m12, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        Tr(cl, S[ri % NS].d12, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        Tr(cl, fCol, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        Tr(cl, fMv, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        Tr(cl, fDep, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        Tr(cl, fOut, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        // Note caller passes slot via g_evalSlot (set right before call, t_busy prevents concurrent)
        extern int g_curEvalSlot;
        int sl = g_curEvalSlot;
        auto pe = g_pe[sl]; if (!pe) return false;
        pe->Set("Color", fCol); pe->Set("MotionVectors", fMv); pe->Set("Depth", fDep); pe->Set("Output", fOut);
        int rst = (InterlockedCompareExchange(&g_resetN, 0, 0) > 0) ? 1 : 0;
        if (rst) InterlockedDecrement(&g_resetN);
        pe->Set("Reset", rst);
        pe->Set("Jitter.Offset.X", c_jx); pe->Set("Jitter.Offset.Y", c_jy);
        pe->Set("MV.Scale.X", (float)iW * c_mvMulX); pe->Set("MV.Scale.Y", (float)iH * c_mvMulY);
        int er = fnEval(cl, g_h, pe, nullptr);
        Tr(cl, fOut, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Cp12(cl, S[sl].o12, fOut);
        Tr(cl, S[sl].o12, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        Tr(cl, fOut, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        HRESULT ch = cl->Close();
        return !FAILED(ch) && er == NGX_RESULT_SUCCESS;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int g_curEvalSlot = 0;

static bool SubmitSyncPOD(ID3D11DeviceContext* ctx, int ri) {
    __try {
        ID3D11DeviceContext4* c4 = nullptr;
        if (FAILED(ctx->QueryInterface(__uuidof(ID3D11DeviceContext4), (void**)&c4)) || !c4) return false;
        uint64_t sq = ++g_seq;
        c4->Signal(f11In, sq); g_q12->Wait(f12In, sq);
        ID3D12CommandList* arr[1] = { g_cl[ri] }; g_q12->ExecuteCommandLists(1, arr);
        g_q12->Signal(f12Out, sq);
        UINT64 rv = ++g_recSeq; g_q12->Signal(fRec, rv); g_afv[ri] = rv;
        c4->Wait(f11Out, sq); c4->Release();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static int PickFreeRing() {
    for (int n = 0; n < RING; n++) {
        int c = (g_ringI + n) % RING;
        if (g_afv[c] == 0 || fRec->GetCompletedValue() >= g_afv[c]) { g_ringI = (c + 1) % RING; return c; }
    }
    return -1;
}

// Records CS_Prep (t1 linear -> sRGB into c11u) and copies MV/depth into slot. Returns true if recorded.
static bool PrepInputsPOD(ID3D11DeviceContext* ctx, int sl, ID3D11Texture2D* t1, ID3D11Resource* mR, ID3D11Resource* dR, bool prepColor) {
    __try {
        if (prepColor) {
            if (g_t1Key[sl] != t1 || !g_t1Srv[sl]) {
                if (g_t1Srv[sl]) { g_t1Srv[sl]->Release(); g_t1Srv[sl] = nullptr; }
                D3D11_SHADER_RESOURCE_VIEW_DESC sd = {}; sd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1;
                ID3D11Device* dv = nullptr; t1->GetDevice(&dv); if (dv) { dv->CreateShaderResourceView(t1, &sd, &g_t1Srv[sl]); dv->Release(); }
                g_t1Key[sl] = t1;
            }
            if (!g_t1Srv[sl] || !g_csPrep || !S[sl].c11u) return false;
            ctx->CSSetShader(g_csPrep, nullptr, 0);
            ctx->CSSetShaderResources(0, 1, &g_t1Srv[sl]);
            ctx->CSSetUnorderedAccessViews(0, 1, &S[sl].c11u, nullptr);
            ctx->Dispatch((iW + 15) / 16, (iH + 15) / 16, 1);
            ID3D11UnorderedAccessView* nu = nullptr; ctx->CSSetUnorderedAccessViews(0, 1, &nu, nullptr);
            ID3D11ShaderResourceView* ns = nullptr; ctx->CSSetShaderResources(0, 1, &ns);
            ctx->CSSetShader(nullptr, nullptr, 0);
        }
        ctx->CopyResource(S[sl].m11, mR); ctx->CopyResource(S[sl].d11, dR);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// AA overlay: runs on immediate ctx after o_DispImm and PrepInputsPOD already recorded; writes FSR4 back into u0Uav via CS_Write
static bool ExecAAOverlayPOD(ID3D11DeviceContext* ctx, int sl, int ri, ID3D11UnorderedAccessView* u0Uav) {
    __try {
        g_curEvalSlot = sl;
        auto cl = g_cl[ri];
        // Start command list recording (RunEvalRecordPOD closes it)
        if (FAILED(g_al[ri]->Reset()) || FAILED(cl->Reset(g_al[ri], nullptr))) return false;
        if (!RunEvalRecordPOD(cl, ri)) return false;
        if (!SubmitSyncPOD(ctx, ri)) return false;
        // Queue is now on D3D11 side waiting f11Out: run CS_Write into u0Uav
        ctx->CSSetShader(g_csWrite, nullptr, 0);
        ctx->CSSetShaderResources(0, 1, &S[sl].o11s);
        ctx->CSSetUnorderedAccessViews(0, 1, &u0Uav, nullptr);
        ctx->Dispatch((oW + 15) / 16, (oH + 15) / 16, 1);
        ID3D11UnorderedAccessView* nu = nullptr; ctx->CSSetUnorderedAccessViews(0, 1, &nu, nullptr);
        ID3D11ShaderResourceView* ns = nullptr; ctx->CSSetShaderResources(0, 1, &ns);
        ctx->CSSetShader(nullptr, nullptr, 0);
        InterlockedIncrement(&g_aaN);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static void GetEffectiveUpsDims(UINT gameW, UINT gameH, UINT* outW, UINT* outH) { (void)c_panelLink; (void)c_optRatioEn;
    if (c_panelLink && c_optRatioEn) {
        float r = c_optRatio; if (r < 1.0f) r = 1.0f; if (r > 6.0f) r = 6.0f;
        uint32_t w = ((uint32_t)(g_dispW / r)) & ~7u, h = ((uint32_t)(g_dispH / r)) & ~7u;
        if (w >= 320 && w <= g_dispW && h >= 180 && h <= g_dispH) { *outW = w; *outH = h; return; }
    }
    *outW = gameW; *outH = gameH;
}
static void ResampleCS_POD(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* srv, ID3D11UnorderedAccessView* uav, uint32_t w, uint32_t h) {
    ctx->CSSetShaderResources(0, 1, &srv);
    ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    ctx->Dispatch((w + 15) / 16, (h + 15) / 16, 1);
    ID3D11UnorderedAccessView* nu = nullptr; ctx->CSSetUnorderedAccessViews(0, 1, &nu, nullptr);
    ID3D11ShaderResourceView* ns = nullptr; ctx->CSSetShaderResources(0, 1, &ns);
}

// Upscale overlay: FSR4 upscales into o11 and copies to EASU u0 resource; returns true if written (skip native EASU)
static bool ExecUpsPOD(ID3D11DeviceContext* ctx, int sl, ID3D11Resource* t0Res, ID3D11Resource* u0Res) {
    __try {
        if (!g_h || !t0Res || !u0Res) return false;
        int ri = PickFreeRing(); if (ri < 0) { InterlockedIncrement(&g_err); return false; }
        ctx->CopyResource(S[sl].c11, t0Res); // exact native tonemapped sRGB input from game (no resampling!)
        g_curEvalSlot = sl;
        auto cl = g_cl[ri];
        if (FAILED(g_al[ri]->Reset()) || FAILED(cl->Reset(g_al[ri], nullptr))) { InterlockedIncrement(&g_err); return false; }
        if (!RunEvalRecordPOD(cl, ri)) { InterlockedIncrement(&g_err); return false; }
        if (!SubmitSyncPOD(ctx, ri)) return false;
        ctx->CopyResource(u0Res, S[sl].o11);
        InterlockedIncrement(&g_upN);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_err); return false; }
}

static bool MatchTss(ID3D11DeviceContext* ctx, ID3D11Resource** mO, ID3D11Resource** dO, ID3D11Texture2D** t1O, ID3D11UnorderedAccessView** u0O, UINT* twO, UINT* thO, UINT* uwO, UINT* uhO) {
    *mO = nullptr; *dO = nullptr; *t1O = nullptr; *u0O = nullptr;
    __try {
        ID3D11UnorderedAccessView* uv[2] = {}; ctx->CSGetUnorderedAccessViews(0, 2, uv);
        if (!uv[0] || !uv[1]) return false;
        ID3D11ShaderResourceView* sv[4] = {}; ctx->CSGetShaderResources(0, 4, sv);
        if (!sv[1] || !sv[2] || !sv[3]) return false;
        ID3D11Texture2D *t1 = nullptr, *tm = nullptr, *td = nullptr; ID3D11Resource *r1 = nullptr, *rm = nullptr, *rd = nullptr;
        sv[1]->GetResource(&r1); if (r1) { r1->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t1); r1->Release(); }
        sv[3]->GetResource(&rm); if (rm) { rm->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tm); }
        sv[2]->GetResource(&rd); if (rd) { rd->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&td); }
        bool ok = false; UINT tw = 0, th = 0, uw = 0, uh = 0;
        if (t1 && tm && td) {
            D3D11_TEXTURE2D_DESC m = {}, c = {}, ud = {}; tm->GetDesc(&m); t1->GetDesc(&c);
            ID3D11Resource* ures = nullptr; uv[0]->GetResource(&ures);
            if (ures) { ID3D11Texture2D* ut = nullptr; ures->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&ut); if (ut) { ut->GetDesc(&ud); ut->Release(); } ures->Release(); }
            tw = m.Width; th = m.Height; uw = ud.Width; uh = ud.Height;
            if (m.Format == DXGI_FORMAT_R16G16_FLOAT && m.Width >= 1000 && c.Width == m.Width && c.Height == m.Height) {
                ID3D11Buffer *b0 = nullptr, *b1 = nullptr;
                ctx->CSGetConstantBuffers(0, 1, &b0); ctx->CSGetConstantBuffers(1, 1, &b1);
                if (b0 && b1) { D3D11_BUFFER_DESC d0 = {}, d1 = {}; b0->GetDesc(&d0); b1->GetDesc(&d1); ok = (d0.ByteWidth == 16 && d1.ByteWidth >= 256); }
            }
        }
        if (t1) t1->Release(); if (rm) rm->Release(); if (tm) tm->Release(); if (rd) rd->Release(); if (td) td->Release();
        if (!ok) return false;
        sv[3]->GetResource(mO); sv[2]->GetResource(dO);
        { ID3D11Resource* tr = nullptr; sv[1]->GetResource(&tr); if (tr) { tr->QueryInterface(__uuidof(ID3D11Texture2D), (void**)t1O); tr->Release(); } }
        // Borrow uv[0] pointer for immediate context: AddRef once here to match caller's single Release
        uv[0]->AddRef(); *u0O = uv[0];
        *twO = tw; *thO = th; *uwO = uw; *uhO = uh;
        return (*mO && *dO && *t1O && *u0O);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool MatchEasu(ID3D11DeviceContext* ctx, ID3D11Resource** tO, ID3D11Resource** uO, UINT* wi, UINT* hi, UINT* wu, UINT* hu) {
    *tO = nullptr; *uO = nullptr;
    __try {
        ID3D11ShaderResourceView* sv[2] = {}; ctx->CSGetShaderResources(0, 2, sv);
        ID3D11UnorderedAccessView* uv[1] = {}; ctx->CSGetUnorderedAccessViews(0, 1, uv);
        if (!sv[0] || sv[1] || !uv[0]) return false;
        ID3D11Texture2D *ti = nullptr, *to = nullptr; D3D11_TEXTURE2D_DESC id = {}, od = {};
        ID3D11Resource *ri = nullptr, *ro = nullptr;
        sv[0]->GetResource(&ri); if (ri) ri->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&ti);
        uv[0]->GetResource(&ro); if (ro) ro->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&to);
        bool ok = false;
        if (ti && to) {
            ti->GetDesc(&id); to->GetDesc(&od);
            ok = (id.Format == DXGI_FORMAT_R8G8B8A8_UNORM && od.Format == DXGI_FORMAT_R8G8B8A8_UNORM &&
                  od.Width > id.Width && id.Width >= 400 && od.Width >= 1280);
        }
        if (ti) { *wi = id.Width; *hi = id.Height; ti->Release(); }
        if (to) { *wu = od.Width; *hu = od.Height; to->Release(); }
        if (ri) ri->Release(); if (ro) ro->Release();
        if (!ok) return false;
        sv[0]->GetResource(tO); uv[0]->GetResource(uO);
        return (*tO && *uO);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static void WINAPI D_DispImm(ID3D11DeviceContext* ctx, UINT a, UINT b, UINT d) {
    // dispatch gate below
    if (!t_busy && ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        ID3D11Resource *mR = nullptr, *dR = nullptr, *t0R = nullptr, *u0R = nullptr;
        ID3D11Texture2D* t1T = nullptr; ID3D11UnorderedAccessView* u0Uav = nullptr;
        UINT tw = 0, th = 0, uw = 0, uh = 0;
        if (MatchTss(ctx, &mR, &dR, &t1T, &u0Uav, &tw, &th, &uw, &uh)) {
            InterlockedExchange(&g_twLog, (LONG)tw); InterlockedExchange(&g_thLog, (LONG)th);
            { ID3D11ShaderResourceView* keepSv[4] = {}; ctx->CSGetShaderResources(0, 4, keepSv);
              if (keepSv[3] && keepSv[2]) {
                  keepSv[3]->AddRef(); keepSv[2]->AddRef();
                  if (g_mvKeep) g_mvKeep->Release(); if (g_depKeep) g_depKeep->Release();
                  g_mvKeep = keepSv[3]; g_depKeep = keepSv[2]; InterlockedExchange(&g_mvKeepReady, 1);
              } }
            if (o_DispImm) o_DispImm(ctx, a, b, d); // always run native TAA first for state & fallback
            if (BuildCore(ctx)) {
                t_busy = true;
                static LONG s_tc = 0;
                int sl = (InterlockedIncrement(&s_tc) - 1) % NS;
                if (tw >= g_dispW - 16) {
                    // AA mode (FSR1 OFF)
                    InterlockedExchange(&g_taaSmall, 0);
                    if (EnsureMode(0, tw, th, uw, uh) && g_h) {
                        int ri = PickFreeRing();
                        if (ri >= 0 && PrepInputsPOD(ctx, sl, t1T, mR, dR, true)) ExecAAOverlayPOD(ctx, sl, ri, u0Uav);
                    }
                } else {
                    // FSR1 ON (internal smaller than display) -> capture MV/depth for EASU replacement
                    InterlockedExchange(&g_taaSmall, 1);
                    if (EnsureMode(2, tw, th, g_dispW, g_dispH)) {
                        __try { ctx->CopyResource(S[sl].m11, mR); ctx->CopyResource(S[sl].d11, dR); } __except (EXCEPTION_EXECUTE_HANDLER) {}
                        InterlockedExchange(&g_lastSl, sl);
                        InterlockedExchange(&g_mvReady, 1);
                    }
                }
                t_busy = false;
            }
            InterlockedIncrement(&g_tssN);
            if (mR) mR->Release(); if (dR) dR->Release(); if (t1T) t1T->Release(); if (u0Uav) u0Uav->Release();
            return;
        }
        UINT wi = 0, hi = 0, wu = 0, hu = 0;
        if (g_taaSmall && MatchEasu(ctx, &t0R, &u0R, &wi, &hi, &wu, &hu)) {
            bool done = false;
            UINT eiw2 = wi, eih2 = hi; GetEffectiveUpsDims(wi, hi, &eiw2, &eih2);
            if (EnsureMode(2, eiw2, eih2, wu, hu) && g_h && g_mvReady) {
                t_busy = true; done = ExecUpsPOD(ctx, (int)InterlockedCompareExchange(&g_lastSl, 0, 0), t0R, u0R); t_busy = false;
            }
            t0R->Release(); u0R->Release();
            if (done) return; // FSR4 result written to EASU u0 - skip native EASU
            InterlockedIncrement(&g_fb);
            // fallback native EASU once
        }
    }
    if (o_DispImm) o_DispImm(ctx, a, b, d);
}
static void WINAPI D_DispDef(ID3D11DeviceContext* ctx, UINT a, UINT b, UINT d) { if (o_DispDef) o_DispDef(ctx, a, b, d); }

static DWORD WINAPI Worker(LPVOID) {
    Log("UnifiedFsrBridge worker start");
    // INI refresh loop runs alongside hooks
    Sleep(1500);
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* im = nullptr; ID3D11DeviceContext* df = nullptr; D3D_FEATURE_LEVEL fl;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &im)) || !dev || !im) { Log("WARP fail"); return 1; }
    dev->CreateDeferredContext(0, &df);
    bool b1 = DevHooks::PatchDispatch((uint8_t*)(*(void***)im)[41], (void*)&D_DispImm, (void**)&o_DispImm);
    uint8_t* fD = (uint8_t*)(*(void***)df)[41]; uint8_t* fI = (uint8_t*)(*(void***)im)[41];
    bool b2 = (fD == fI) ? (o_DispDef = o_DispImm, true) : DevHooks::PatchDispatch(fD, (void*)&D_DispDef, (void**)&o_DispDef);
    // Hook CreateTexture2D and RSSetViewports on game device (install on WARP shares same d3d11.dll function code addresses)
    bool b3 = DevHooks::InstallDeviceHooks(dev, im);
    DevHooks::g_ctFilter = CTFilterCb;
    DevHooks::g_vpFilter = VPFilterCb;
    Log("Hooks installed disp=%d/%d devHooks=%d (ct=%p vp=%p)", (int)b1, (int)b2, (int)b3);

    LONG prevA = 0, prevU = 0;
    for (int i = 0; i < 600; i++) {
        Sleep(i < 10 ? 500 : 1000);
        if (i % 10 == 9) {
            LONG a = g_aaN, u = g_upN;
            Log("Stats(10s): AA fps=%.1f Upscale fps=%.1f | aa=%ld up=%ld tss=%ld fb=%ld err=%ld rsTex=%ld rsVp=%ld taaDims=%ldx%ld panR=%.3f/%d",
                (double)(a - prevA) / 10.0, (double)(u - prevU) / 10.0, a, u, g_tssN, g_fb, g_err, g_rsTexCnt, g_rsVpCnt, (int)g_twLog, (int)g_thLog, (double)c_optRatio, (int)c_optRatioEn);
            prevA = a; prevU = u;
        }
    }
    return 0;
}
} // namespace Uni

// Background INI refresher started from Worker via separate simple thread inside DllMain-created worker
static DWORD WINAPI IniRefreshWorker(LPVOID) {
    for (int i = 0; i < 36000; i++) {
        Uni::c_rsEn = Uni::ReadIniF("RenderScaleEnabled", 0.0f);
        Uni::c_rsPct = Uni::ReadIniF("Percent", 75.0f);
        Uni::c_colorSrc = Uni::ReadIniF("ColorSource", 0.0f);
        Uni::c_mvMulX = Uni::ReadIniF("MVScaleMulX", 1.0f);
        Uni::c_mvMulY = Uni::ReadIniF("MVScaleMulY", 1.0f);
        Uni::c_jx = Uni::ReadIniF("JitterX", 0.0f);
        Uni::c_jy = Uni::ReadIniF("JitterY", 0.0f);
        Uni::c_pqAA = (LONG)Uni::ReadIniF("PerfQualityAA", 5.0f);
        Uni::c_flAA = (LONG)Uni::ReadIniF("FlagsAA", 72.0f);
        Uni::c_pqUp = (LONG)Uni::ReadIniF("PerfQualityUp", 2.0f);
        Uni::c_flUp = (LONG)Uni::ReadIniF("FlagsUp", 74.0f);
        Uni::ReadOptiPanelIni();
        static int s_prevR = 0, s_prevEn = -1, s_prevM = -999;
        int re = (int)Uni::c_optRatioEn; int rv = (int)(Uni::c_optRatio * 1000.0f + 0.5f); int rm = (int)Uni::c_optModel;
        if (re != s_prevEn || rv != s_prevR || rm != s_prevM) {
            s_prevEn = re; s_prevR = rv; s_prevM = rm;
            Uni::Log("OptiPanel state: ratioOverride=%d ratio=%.3f (target scene render scale on next FSR1 toggle) modelIdx=%d", re, (double)Uni::c_optRatio, rm);
        }
        Sleep(300);
    }
    return 0;
}

BOOL APIENTRY DllMain(HMODULE m, DWORD r, LPVOID) {
    if (r == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(m);
        HANDLE h1 = CreateThread(nullptr, 0, IniRefreshWorker, nullptr, 0, nullptr); if (h1) CloseHandle(h1);
        HANDLE h2 = CreateThread(nullptr, 0, Uni::Worker, nullptr, 0, nullptr); if (h2) CloseHandle(h2);
    }
    return TRUE;
}
