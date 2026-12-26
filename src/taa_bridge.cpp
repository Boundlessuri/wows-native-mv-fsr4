#include "bridge_stats.h"
#include <d3dcompiler.h>
#include "ngx_abi.h"
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <mutex>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace Bridge {

typedef void (WINAPI *PFN_Dispatch)(ID3D11DeviceContext*, UINT, UINT, UINT);
typedef HRESULT (WINAPI *PFN_FinishCmdList)(ID3D11DeviceContext*, BOOL, ID3D11CommandList**);
typedef void (WINAPI *PFN_ExecCmdList)(ID3D11DeviceContext*, ID3D11CommandList*, BOOL);
typedef int (WINAPI *PFN_NgxInit)(unsigned long long, const wchar_t*, ID3D12Device*, const void*, int);
typedef int (WINAPI *PFN_NgxGetP)(NVSDK_NGX_Parameter**);
typedef int (WINAPI *PFN_NgxCreate)(ID3D12GraphicsCommandList*, NVSDK_NGX_Feature, NVSDK_NGX_Parameter*, NVSDK_NGX_Handle**);
typedef int (WINAPI *PFN_NgxEval)(ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle*, NVSDK_NGX_Parameter*, void*);

static PFN_Dispatch o_DispImm = nullptr, o_DispDef = nullptr;
static PFN_FinishCmdList o_FinishDef = nullptr;
static PFN_ExecCmdList o_ExecImm = nullptr;

static PFN_NgxInit fnNgxInit = nullptr;
static PFN_NgxGetP fnNgxGetP = nullptr;
static PFN_NgxCreate fnNgxCreate = nullptr;
static PFN_NgxEval fnNgxEval = nullptr;

BridgeStats* g_stats = nullptr;
typedef void (*LogFn)(const char*);
static LogFn g_logCb = nullptr;
void SetLogger(LogFn cb) { g_logCb = cb; }
void Log(const char* fmt, ...) {
    if (!g_logCb) return;
    char b[1024]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof(b), fmt, ap); va_end(ap);
    g_logCb(b);
}

static ID3D12Resource *g_fCol = nullptr, *g_fMv = nullptr, *g_fDep = nullptr, *g_fOut = nullptr;

static const int NUM_SLOTS = 4;
struct Slot {
    ID3D11Texture2D* colX11 = nullptr; ID3D11UnorderedAccessView* colX11Uav = nullptr;
    ID3D11Texture2D* mvX11 = nullptr;
    ID3D11Texture2D* depX11 = nullptr;
    ID3D11Texture2D* outX11 = nullptr; ID3D11ShaderResourceView* outXSrv11 = nullptr;
    ID3D12Resource* colX12 = nullptr; ID3D12Resource* mvX12 = nullptr; ID3D12Resource* depX12 = nullptr; ID3D12Resource* outX12 = nullptr;
};
static Slot g_slots[NUM_SLOTS];

static ID3D11Device* g_dev11 = nullptr;
static ID3D12Device* g_dev12 = nullptr;
static ID3D12CommandQueue* g_q12 = nullptr;
static ID3D11Fence* g_f11In = nullptr, *g_f11Out = nullptr;
static ID3D12Fence* g_f12In = nullptr, *g_f12Out = nullptr;

static const int RING = 64;
static ID3D12CommandAllocator* g_al[RING] = {};
static ID3D12GraphicsCommandList* g_cl[RING] = {};
static UINT64 g_alFenceVal[RING] = {};
static int g_ringIdx = 0;
static ID3D12Fence* g_recFence = nullptr;
static UINT64 g_recSeq = 0;

static ID3D11ComputeShader* g_csPrep = nullptr;
static ID3D11ComputeShader* g_csWrite = nullptr;
static ID3D11ShaderResourceView* g_t1Srv[NUM_SLOTS] = {};
static ID3D11Texture2D* g_t1Key[NUM_SLOTS] = {};

static NVSDK_NGX_Handle* g_handle = nullptr;
static uint32_t g_w = 0, g_h = 0;
static volatile LONG64 g_seq = 0;
static bool s_resBuilt = false;

static std::mutex g_lock;
struct BatchEntry {
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11CommandList* list = nullptr;
    int slot = 0;
    uint64_t seq = 0;
    ID3D11UnorderedAccessView* uav = nullptr;
    bool resetFlag = false;
};
static const int PEND_CAP = 256;
static BatchEntry g_pending[PEND_CAP];
static int g_pendWrite = 0;

static void Tr(ID3D12GraphicsCommandList* cl, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    if (a == b) return;
    D3D12_RESOURCE_BARRIER bar = {};
    bar.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bar.Transition.pResource = r; bar.Transition.StateBefore = a; bar.Transition.StateAfter = b; bar.Transition.Subresource = 0xFFFFFFFF;
    cl->ResourceBarrier(1, &bar);
}

static void CopyTex(ID3D12GraphicsCommandList* cl, ID3D12Resource* dst, ID3D12Resource* src) {
    D3D12_TEXTURE_COPY_LOCATION dl = {}; dl.pResource = dst; dl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION sl = {}; sl.pResource = src; sl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    cl->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
}

static bool MakeSharedTex11(ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT fmt, UINT bindFlags, ID3D11Texture2D** outT) {
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = fmt; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = bindFlags;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    return SUCCEEDED(dev->CreateTexture2D(&td, nullptr, outT)) && *outT != nullptr;
}

static bool OpenShared12(ID3D11Texture2D* t, ID3D12Resource** r12) {
    IDXGIResource1* ri = nullptr;
    if (FAILED(t->QueryInterface(__uuidof(IDXGIResource1), (void**)&ri))) return false;
    HANDLE hh = nullptr;
    HRESULT ch = ri->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &hh);
    ri->Release();
    HRESULT oh = (hh ? g_dev12->OpenSharedHandle(hh, __uuidof(ID3D12Resource), (void**)r12) : E_FAIL);
    return SUCCEEDED(ch) && SUCCEEDED(oh) && *r12 != nullptr;
}

static bool MakePureD3D12Tex(DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initSt, ID3D12Resource** outR) {
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = g_w; rd.Height = g_h;
    rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.Format = fmt; rd.SampleDesc.Count = 1; rd.Flags = flags;
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    return SUCCEEDED(g_dev12->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initSt, nullptr, __uuidof(ID3D12Resource), (void**)outR)) && *outR != nullptr;
}

static bool InitFeature() {
    __try {
        HMODULE opti = nullptr;
        HMODULE mDxgi = GetModuleHandleW(L"dxgi.dll");
        if (mDxgi && GetProcAddress(mDxgi, "NVSDK_NGX_D3D12_Init")) opti = mDxgi;
        if (!opti) { HMODULE mOpt = GetModuleHandleW(L"OptiScaler.dll"); if (mOpt && GetProcAddress(mOpt, "NVSDK_NGX_D3D12_Init")) opti = mOpt; }
        if (!opti) { HMODULE hTry = nullptr; if (GetModuleHandleW(L"dxgi.dll")) hTry = GetModuleHandleW(L"dxgi.dll"); if (hTry && GetProcAddress(hTry, "NVSDK_NGX_D3D12_Init")) opti = hTry; }
        if (!opti) { Log("OptiScaler module not loaded"); return false; }
        fnNgxInit = (PFN_NgxInit)GetProcAddress(opti, "NVSDK_NGX_D3D12_Init");
        fnNgxGetP = (PFN_NgxGetP)GetProcAddress(opti, "NVSDK_NGX_D3D12_GetParameters");
        fnNgxCreate = (PFN_NgxCreate)GetProcAddress(opti, "NVSDK_NGX_D3D12_CreateFeature");
        fnNgxEval = (PFN_NgxEval)GetProcAddress(opti, "NVSDK_NGX_D3D12_EvaluateFeature");
        if (!fnNgxInit || !fnNgxGetP || !fnNgxCreate || !fnNgxEval) return false;

        wchar_t dp[MAX_PATH] = {}; GetModuleFileNameW(nullptr, dp, MAX_PATH); wchar_t* sl = wcsrchr(dp, L'\\'); if (sl) *(sl+1) = 0;
        int ir = fnNgxInit(0x1337ULL, dp, g_dev12, nullptr, 15);
        Log("NVSDK_NGX_D3D12_Init=0x%x", (unsigned)ir);

        NVSDK_NGX_Parameter* pc = nullptr;
        if (fnNgxGetP(&pc) != NGX_RESULT_SUCCESS || !pc) return false;
        pc->Set("Width", (unsigned int)g_w);
        pc->Set("Height", (unsigned int)g_h);
        pc->Set("OutWidth", (unsigned int)g_w);
        pc->Set("OutHeight", (unsigned int)g_h);
        pc->Set("PerfQualityValue", (int)5);
        pc->Set("DLSS.Feature.Create.Flags", (int)72);

        ID3D12CommandAllocator* al = nullptr; ID3D12GraphicsCommandList* cl = nullptr;
        g_dev12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&al);
        g_dev12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, al, nullptr, __uuidof(ID3D12GraphicsCommandList), (void**)&cl);
        cl->Close();
        al->Reset(); cl->Reset(al, nullptr);
        int cr = fnNgxCreate(cl, NVSDK_NGX_Feature::SuperSampling, pc, &g_handle);
        HRESULT cch = cl->Close();
        ID3D12CommandList* ls[1] = { cl }; g_q12->ExecuteCommandLists(1, ls);
        ID3D12Fence* ft = nullptr; g_dev12->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&ft);
        HANDLE hev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        g_q12->Signal(ft, 1); ft->SetEventOnCompletion(1, hev); WaitForSingleObject(hev, 15000);
        Log("CreateFeature result=0x%x close=%x handle=%p", (unsigned)cr, (unsigned)cch, g_handle);
        if (g_handle && cr == NGX_RESULT_SUCCESS) { if (g_stats) InterlockedExchange(&g_stats->featureReady, 1); return true; }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("SEH in InitFeature"); return false; }
}

static bool EnsureResources(ID3D11DeviceContext* anyCtx, UINT w, UINT h) {
    std::lock_guard<std::mutex> lk(g_lock);
    if (s_resBuilt) return true;

    ID3D11Device* dev = nullptr; anyCtx->GetDevice(&dev); if (!dev) return false;
    g_dev11 = dev; g_w = w; g_h = h;

    IDXGIDevice1* dxgiDev = nullptr; IDXGIAdapter* ad = nullptr;
    if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice1), (void**)&dxgiDev))) { dxgiDev->GetAdapter(&ad); dxgiDev->Release(); }
    if (!ad) return false;
    if (FAILED(D3D12CreateDevice(ad, D3D_FEATURE_LEVEL_12_0, __uuidof(ID3D12Device), (void**)&g_dev12))) { ad->Release(); return false; }
    D3D12_COMMAND_QUEUE_DESC qd = {}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    g_dev12->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void**)&g_q12);
    ad->Release();

    for (int i = 0; i < RING; i++) {
        if (FAILED(g_dev12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&g_al[i]))) return false;
        if (FAILED(g_dev12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_al[i], nullptr, __uuidof(ID3D12GraphicsCommandList), (void**)&g_cl[i]))) return false;
        g_cl[i]->Close();
    }
    g_dev12->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&g_recFence);

    ID3D11Device5* dev5 = nullptr;
    if (SUCCEEDED(dev->QueryInterface(__uuidof(ID3D11Device5), (void**)&dev5))) {
        dev5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, __uuidof(ID3D11Fence), (void**)&g_f11In);
        dev5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, __uuidof(ID3D11Fence), (void**)&g_f11Out);
        dev5->Release();
    }
    if (!g_f11In || !g_f11Out) return false;
    HANDLE hf1 = nullptr, hf2 = nullptr;
    g_f11In->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &hf1);
    g_f11Out->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &hf2);
    if (FAILED(g_dev12->OpenSharedHandle(hf1, __uuidof(ID3D12Fence), (void**)&g_f12In))) return false;
    if (FAILED(g_dev12->OpenSharedHandle(hf2, __uuidof(ID3D12Fence), (void**)&g_f12Out))) return false;

    // Pure D3D12 FSR textures (exact states after eval assumed)
    if (!MakePureD3D12Tex(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, &g_fCol)) return false;
    if (!MakePureD3D12Tex(DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, &g_fMv)) return false;
    if (!MakePureD3D12Tex(DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, &g_fDep)) return false;
    if (!MakePureD3D12Tex(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &g_fOut)) return false;

    const char* csPrepH = "Texture2D<float4> colSrc : register(t0); RWTexture2D<float4> colDst : register(u0); [numthreads(16,16,1)] void main(uint3 id : SV_DispatchThreadID) { uint w, h; colDst.GetDimensions(w, h); if (id.x >= w || id.y >= h) return; float3 c = colSrc.Load(int3((int)id.x, (int)id.y, 0)).rgb; colDst[id.xy] = float4(saturate(pow(max(c, 0.0), 1.0 / 2.2)), 1.0); }";
    const char* csWriteH = "Texture2D<float4> fsSrc : register(t0); RWTexture2D<float4> outDst : register(u0); [numthreads(16,16,1)] void main(uint3 id : SV_DispatchThreadID) { uint w, h; outDst.GetDimensions(w, h); if (id.x >= w || id.y >= h) return; float3 s = fsSrc.Load(int3((int)id.x, (int)id.y, 0)).rgb; outDst[id.xy] = float4(pow(max(s, 0.0), 2.2), 1.0); }";
    ID3DBlob *b1 = nullptr, *b2 = nullptr;
    if (FAILED(D3DCompile(csPrepH, strlen(csPrepH), "p", nullptr, nullptr, "main", "cs_5_0", 0, 0, &b1, nullptr))) return false;
    if (FAILED(D3DCompile(csWriteH, strlen(csWriteH), "w", nullptr, nullptr, "main", "cs_5_0", 0, 0, &b2, nullptr))) return false;
    dev->CreateComputeShader(b1->GetBufferPointer(), b1->GetBufferSize(), nullptr, &g_csPrep); b1->Release();
    dev->CreateComputeShader(b2->GetBufferPointer(), b2->GetBufferSize(), nullptr, &g_csWrite); b2->Release();

    for (int i = 0; i < NUM_SLOTS; i++) {
        Slot& s = g_slots[i];
        if (!MakeSharedTex11(dev, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, &s.colX11)) return false;
        if (!MakeSharedTex11(dev, w, h, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE, &s.mvX11)) return false;
        if (!MakeSharedTex11(dev, w, h, DXGI_FORMAT_R32_FLOAT, D3D11_BIND_SHADER_RESOURCE, &s.depX11)) return false;
        if (!MakeSharedTex11(dev, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE, &s.outX11)) return false;
        D3D11_UNORDERED_ACCESS_VIEW_DESC cud = {}; cud.Format = DXGI_FORMAT_R8G8B8A8_UNORM; cud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        dev->CreateUnorderedAccessView(s.colX11, &cud, &s.colX11Uav);
        D3D11_SHADER_RESOURCE_VIEW_DESC osd = {}; osd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; osd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; osd.Texture2D.MipLevels = 1;
        dev->CreateShaderResourceView(s.outX11, &osd, &s.outXSrv11);
        if (!OpenShared12(s.colX11, &s.colX12) || !OpenShared12(s.mvX11, &s.mvX12) || !OpenShared12(s.depX11, &s.depX12) || !OpenShared12(s.outX11, &s.outX12)) return false;
    }
    s_resBuilt = true;
    return InitFeature();
}

static void PrepInputsPOD(ID3D11DeviceContext* ctx, int slotIdx, ID3D11Texture2D* t1, ID3D11Texture2D* mvT3, ID3D11Texture2D* depT2) {
    __try {
        Slot& s = g_slots[slotIdx];
        if (g_t1Key[slotIdx] != t1) {
            if (g_t1Srv[slotIdx]) { g_t1Srv[slotIdx]->Release(); g_t1Srv[slotIdx] = nullptr; }
            ID3D11Device* dev = nullptr; t1->GetDevice(&dev);
            D3D11_SHADER_RESOURCE_VIEW_DESC sd = {}; sd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1;
            if (dev) { dev->CreateShaderResourceView(t1, &sd, &g_t1Srv[slotIdx]); dev->Release(); }
            g_t1Key[slotIdx] = t1;
        }
        if (!g_t1Srv[slotIdx] || !s.colX11Uav || !g_csPrep) return;
        ctx->CSSetShader(g_csPrep, nullptr, 0);
        ctx->CSSetShaderResources(0, 1, &g_t1Srv[slotIdx]);
        ctx->CSSetUnorderedAccessViews(0, 1, &s.colX11Uav, nullptr);
        ctx->Dispatch((g_w + 15) / 16, (g_h + 15) / 16, 1);
        ID3D11UnorderedAccessView* nu = nullptr; ctx->CSSetUnorderedAccessViews(0, 1, &nu, nullptr);
        ID3D11ShaderResourceView* ns = nullptr; ctx->CSSetShaderResources(0, 1, &ns);
        ctx->CSSetShader(nullptr, nullptr, 0);
        ctx->CopyResource(s.mvX11, mvT3);
        ctx->CopyResource(s.depX11, depT2);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void RunBridgeOnImmediatePOD(ID3D11DeviceContext* ctxImm, int slotIdx, uint64_t seq, ID3D11UnorderedAccessView* u0Uav, bool doReset) {
    __try {
        if (!ctxImm || !u0Uav || !g_csWrite || !g_handle) return;
        Slot& s = g_slots[slotIdx];

        // Pick a free allocator from ring WITHOUT blocking CPU
        int ri = -1;
        for (int n = 0; n < RING; n++) {
            int cand = (g_ringIdx + n) % RING;
            if (g_alFenceVal[cand] == 0 || g_recFence->GetCompletedValue() >= g_alFenceVal[cand]) { ri = cand; break; }
        }
        if (ri < 0) {
            Log("ring full: recDone=%llu f11In=%lld f12Out=%lld f11OutDoneD11=%lld seqNow=%lld", (unsigned long long)g_recFence->GetCompletedValue(), (long long)g_f11In->GetCompletedValue(), (long long)g_f12Out->GetCompletedValue(), (long long)g_f11Out->GetCompletedValue(), (long long)g_seq);
            if (g_stats) InterlockedIncrement(&g_stats->errors);
            return;
        }
        g_ringIdx = (ri + 1) % RING;

        ID3D12CommandAllocator* al = g_al[ri];
        ID3D12GraphicsCommandList* cl = g_cl[ri];
        HRESULT ar = al->Reset(); HRESULT rr = cl->Reset(al, nullptr);
        if (FAILED(ar) || FAILED(rr)) { Log("alloc reset fail ar=%x rr=%x ri=%d fenceDone=%llu fenceNeed=%llu", (unsigned)ar, (unsigned)rr, ri, (unsigned long long)g_recFence->GetCompletedValue(), (unsigned long long)g_alFenceVal[ri]); if (g_stats) InterlockedIncrement(&g_stats->errors); return; }

        // Shared transfer inputs: COMMON -> COPY_SOURCE; outX: COMMON -> COPY_DEST
        Tr(cl, s.colX12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Tr(cl, s.mvX12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Tr(cl, s.depX12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Tr(cl, s.outX12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);

        // Pure FSR textures -> COPY_DEST / UAV
        Tr(cl, g_fCol, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        Tr(cl, g_fMv, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        Tr(cl, g_fDep, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        Tr(cl, g_fOut, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);

        CopyTex(cl, g_fCol, s.colX12);
        CopyTex(cl, g_fMv, s.mvX12);
        CopyTex(cl, g_fDep, s.depX12);

        Tr(cl, s.colX12, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        Tr(cl, s.mvX12, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        Tr(cl, s.depX12, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);

        Tr(cl, g_fCol, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        Tr(cl, g_fMv, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        Tr(cl, g_fDep, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        Tr(cl, g_fOut, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        // Persistent per-ring-slot parameter map (reused after GPU fence completion - zero leak)
        static NVSDK_NGX_Parameter* g_peMap[RING] = {};
        if (!g_peMap[ri]) {
            if (fnNgxGetP(&g_peMap[ri]) != NGX_RESULT_SUCCESS || !g_peMap[ri]) return;
        }
        NVSDK_NGX_Parameter* pe = g_peMap[ri];
        pe->Set("Color", g_fCol);
        pe->Set("MotionVectors", g_fMv);
        pe->Set("Depth", g_fDep);
        pe->Set("Output", g_fOut);
        pe->Set("Reset", (int)(doReset ? 1 : 0));
        pe->Set("Jitter.Offset.X", 0.0f);
        pe->Set("Jitter.Offset.Y", 0.0f);
        pe->Set("MV.Scale.X", (float)g_w);
        pe->Set("MV.Scale.Y", (float)g_h);
        int er = fnNgxEval(cl, g_handle, pe, nullptr);

        // Copy output -> shared outX12 for D3D11 to read
        Tr(cl, g_fOut, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        CopyTex(cl, s.outX12, g_fOut);
        Tr(cl, s.outX12, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        Tr(cl, g_fOut, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        HRESULT ch = cl->Close();
        if (FAILED(ch) || er != NGX_RESULT_SUCCESS) {
            Log("Eval record failed: er=%x close=%x", (unsigned)er, (unsigned)ch);
            if (g_stats) InterlockedIncrement(&g_stats->errors);
            return;
        }

        ID3D11DeviceContext4* ctx4 = nullptr;
        if (FAILED(ctxImm->QueryInterface(__uuidof(ID3D11DeviceContext4), (void**)&ctx4)) || !ctx4) return;

        // D3D11 immediate waits GPU completion of TSS-deferred work & prior queue work via fence, D3D12 waits on it
        ctx4->Signal(g_f11In, seq);
        g_q12->Wait(g_f12In, seq);
        ID3D12CommandList* arr[1] = { cl };
        g_q12->ExecuteCommandLists(1, arr);
        g_q12->Signal(g_f12Out, seq);
        uint64_t recV = ++g_recSeq;
        g_q12->Signal(g_recFence, recV);
        g_alFenceVal[ri] = recV;
        ctx4->Wait(g_f11Out, seq);
        ctx4->Release();

        ctxImm->CSSetShader(g_csWrite, nullptr, 0);
        ctxImm->CSSetShaderResources(0, 1, &s.outXSrv11);
        ctxImm->CSSetUnorderedAccessViews(0, 1, &u0Uav, nullptr);
        ctxImm->Dispatch((g_w + 15) / 16, (g_h + 15) / 16, 1);
        ID3D11UnorderedAccessView* nu = nullptr; ctxImm->CSSetUnorderedAccessViews(0, 1, &nu, nullptr);
        ID3D11ShaderResourceView* ns = nullptr; ctxImm->CSSetShaderResources(0, 1, &ns);
        ctxImm->CSSetShader(nullptr, nullptr, 0);

        if (g_stats) InterlockedIncrement(&g_stats->bridgedBatches);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (g_stats) InterlockedIncrement(&g_stats->errors);
        Log("SEH in RunBridgeOnImmediate");
    }
}

static bool IsTssPOD(ID3D11DeviceContext* ctx, ID3D11Texture2D** outT1, ID3D11Texture2D** outMv, ID3D11Texture2D** outDep, ID3D11UnorderedAccessView** outUav) {
    __try {
        ID3D11UnorderedAccessView* uv[2] = {}; ctx->CSGetUnorderedAccessViews(0, 2, uv);
        // NOTE: CSGet* on deferred contexts may return borrowed refs - do NOT Release them!
        if (!uv[0] || !uv[1]) return false;
        ID3D11ShaderResourceView* sv[4] = {}; ctx->CSGetShaderResources(0, 4, sv);
        if (!sv[0] || !sv[1] || !sv[2] || !sv[3]) return false;
        // GetResource on SRV AddRefs resource; release ONLY resource, never the SRV view itself
        ID3D11Resource* r = nullptr;
        sv[1]->GetResource(&r); ID3D11Texture2D* t1 = nullptr; if (r) { r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t1); r->Release(); }
        sv[3]->GetResource(&r); ID3D11Texture2D* tm = nullptr; if (r) { r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tm); r->Release(); }
        sv[2]->GetResource(&r); ID3D11Texture2D* td = nullptr; if (r) { r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&td); r->Release(); }
        if (!t1 || !tm || !td) { if (t1) t1->Release(); if (tm) tm->Release(); if (td) td->Release(); return false; }
        D3D11_TEXTURE2D_DESC md = {}, cd = {};
        tm->GetDesc(&md); t1->GetDesc(&cd);
        bool ok = (md.Format == DXGI_FORMAT_R16G16_FLOAT && md.Width >= 1920 && cd.Width == md.Width && cd.Height == md.Height);
        if (ok) {
            ID3D11Buffer *b0 = nullptr, *b1 = nullptr;
            ctx->CSGetConstantBuffers(0, 1, &b0); ctx->CSGetConstantBuffers(1, 1, &b1);
            if (b0 && b1) { D3D11_BUFFER_DESC d0 = {}, d1 = {}; b0->GetDesc(&d0); b1->GetDesc(&d1); ok = (d0.ByteWidth == 16 && d1.ByteWidth == 688); }
            if (b0) b0->Release(); if (b1) b1->Release();
        }
        if (!ok) { t1->Release(); tm->Release(); td->Release(); return false; }
        *outT1 = t1; *outMv = tm; *outDep = td; *outUav = uv[0];
        // outUav borrowed pointer: caller calls AddRef once in HandleTssAfter and Release once at end (net 0 on borrowed if caller releases after AddRef)
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static thread_local bool t_busy = false;
static void HandleTssAfter(ID3D11DeviceContext* ctx, ID3D11Texture2D* t1, ID3D11Texture2D* mv, ID3D11Texture2D* dep, ID3D11UnorderedAccessView* u0uav) {
    if (getenv("SKIP_BRIDGE")) return;
    if (g_stats) { LONG tf = InterlockedIncrement(&g_stats->tssFrames); if (tf <= 3 || tf % 300 == 0) Log("Bridge heartbeat: tss=%ld bridged=%ld errors=%ld pendWrite=%d", tf, g_stats->bridgedBatches, g_stats->errors, g_pendWrite); }
    D3D11_TEXTURE2D_DESC md = {}; mv->GetDesc(&md);
    static bool triedFeature = false;
    if (!EnsureResources(ctx, md.Width, md.Height)) return;
    if (!g_handle && !triedFeature) { triedFeature = true; InitFeature(); }
    if (!g_handle) return;

    t_busy = true;
    static LONG s_ctr = 0;
    int sIdx = (InterlockedIncrement(&s_ctr) - 1) % NUM_SLOTS;
    uint64_t seq = (uint64_t)InterlockedIncrement64(&g_seq);
    PrepInputsPOD(ctx, sIdx, t1, mv, dep);
    u0uav->AddRef();
    bool isDef = (ctx->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED);
    if (!isDef) {
        RunBridgeOnImmediatePOD(ctx, sIdx, seq, u0uav, false);
        u0uav->Release();
    } else {
        ID3D11UnorderedAccessView* evictUav = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_lock);
            int idx = g_pendWrite % PEND_CAP;
            evictUav = g_pending[idx].uav;
            g_pending[idx] = BatchEntry{ ctx, nullptr, sIdx, seq, u0uav, false };
            g_pendWrite++;
        }
        if (evictUav) evictUav->Release();
        t_busy = false;
        return;
    }
    t_busy = false;
}

static void WINAPI D_DispImm(ID3D11DeviceContext* ctx, UINT a, UINT b, UINT d) {
    ID3D11Texture2D *t1 = nullptr, *mv = nullptr, *dep = nullptr;
    ID3D11UnorderedAccessView* uav = nullptr;
    bool hit = (!t_busy && !getenv("NO_IS") && IsTssPOD(ctx, &t1, &mv, &dep, &uav));
    if (o_DispImm) o_DispImm(ctx, a, b, d);
    if (hit) HandleTssAfter(ctx, t1, mv, dep, uav);
    if (t1) t1->Release(); if (mv) mv->Release(); if (dep) dep->Release();
}
static void WINAPI D_DispDef(ID3D11DeviceContext* ctx, UINT a, UINT b, UINT d) {
    ID3D11Texture2D *t1 = nullptr, *mv = nullptr, *dep = nullptr;
    ID3D11UnorderedAccessView* uav = nullptr;
    bool hit = (!t_busy && !getenv("NO_IS") && IsTssPOD(ctx, &t1, &mv, &dep, &uav));
    if (o_DispDef) o_DispDef(ctx, a, b, d);
    if (hit) HandleTssAfter(ctx, t1, mv, dep, uav);
    if (t1) t1->Release(); if (mv) mv->Release(); if (dep) dep->Release();
}

static HRESULT WINAPI D_Finish(ID3D11DeviceContext* ctx, BOOL restore, ID3D11CommandList** ppList) {
    HRESULT hr = o_FinishDef ? o_FinishDef(ctx, restore, ppList) : S_OK;
    if (SUCCEEDED(hr) && ppList && *ppList) {
        std::lock_guard<std::mutex> lk(g_lock);
        int start = g_pendWrite - 1;
        for (int k = 0; k < PEND_CAP; k++) {
            int i = (start - k + PEND_CAP * 2) % PEND_CAP;
            if (g_pending[i].uav != nullptr && g_pending[i].list == nullptr && g_pending[i].ctx == ctx) {
                g_pending[i].list = *ppList;
                break;
            }
        }
    }
    return hr;
}

static void WINAPI D_Exec(ID3D11DeviceContext* ctx, ID3D11CommandList* list, BOOL restore) {
    if (o_ExecImm) o_ExecImm(ctx, list, restore);
    BatchEntry picked{}; bool found = false;
    {
        std::lock_guard<std::mutex> lk(g_lock);
        for (int i = 0; i < PEND_CAP; i++) {
            if (g_pending[i].uav != nullptr && g_pending[i].list == list && ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
                picked = g_pending[i];
                g_pending[i] = BatchEntry{};
                found = true;
                break;
            }
        }
    }
    if (found) {
        t_busy = true;
        RunBridgeOnImmediatePOD(ctx, picked.slot, picked.seq, picked.uav, picked.resetFlag);
        t_busy = false;
        picked.uav->Release();
    }
}

struct CodeW { uint8_t b[256]; int n; };
static bool PatchDispatchTramp(uint8_t* fn, void* detour, void** origOut) {
    int steal = 14, callOff = 7;
    if (fn[callOff] != 0xE8) return false;
    int32_t rel = *(int32_t*)(fn + callOff + 1); uint64_t callAbs = (uint64_t)(fn + callOff + 5 + rel);
    uint8_t buf[64]; int n = 0;
    memcpy(buf, fn, callOff); n += callOff;
    buf[n++] = 0x48; buf[n++] = 0xB8; memcpy(buf + n, &callAbs, 8); n += 8; buf[n++] = 0xFF; buf[n++] = 0xD0;
    if (callOff + 5 < steal) { memcpy(buf + n, fn + callOff + 5, steal - (callOff + 5)); n += steal - (callOff + 5); }
    buf[n++] = 0x48; buf[n++] = 0xB8; uint64_t ret = (uint64_t)(fn + steal); memcpy(buf + n, &ret, 8); n += 8; buf[n++] = 0xFF; buf[n++] = 0xE0;
    uint8_t* tramp = (uint8_t*)VirtualAlloc(NULL, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return false;
    memcpy(tramp, buf, n); FlushInstructionCache(GetCurrentProcess(), tramp, n);
    DWORD op = 0; if (!VirtualProtect(fn, steal, PAGE_EXECUTE_READWRITE, &op)) return false;
    uint8_t p[14] = { 0x48, 0xB8, 0,0,0,0,0,0,0,0, 0xFF, 0xE0, 0x90, 0x90 }; uint64_t da = (uint64_t)detour; memcpy(p + 2, &da, 8);
    memcpy(fn, p, steal); VirtualProtect(fn, steal, op, &op); FlushInstructionCache(GetCurrentProcess(), fn, steal);
    *origOut = tramp; return true;
}

static bool PatchRawInline(uint8_t* fn, void* detour, int steal, void** origOut) {
    uint8_t* tramp = (uint8_t*)VirtualAlloc(NULL, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return false;
    memcpy(tramp, fn, steal);
    tramp[steal] = 0x48; tramp[steal+1] = 0xB8; uint64_t ret = (uint64_t)(fn + steal); memcpy(tramp + steal + 2, &ret, 8);
    tramp[steal+10] = 0xFF; tramp[steal+11] = 0xE0;
    FlushInstructionCache(GetCurrentProcess(), tramp, steal + 12);
    DWORD op = 0; if (!VirtualProtect(fn, steal, PAGE_EXECUTE_READWRITE, &op)) return false;
    uint8_t p[32]; memset(p, 0x90, sizeof(p));
    p[0] = 0x48; p[1] = 0xB8; uint64_t da = (uint64_t)detour; memcpy(p + 2, &da, 8); p[10] = 0xFF; p[11] = 0xE0;
    memcpy(fn, p, steal);
    VirtualProtect(fn, steal, op, &op); FlushInstructionCache(GetCurrentProcess(), fn, steal);
    *origOut = tramp; return true;
}

bool InstallHooks() {
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* imm = nullptr; ID3D11DeviceContext* defc = nullptr;
    D3D_FEATURE_LEVEL fl;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &imm))) return false;
    if (FAILED(dev->CreateDeferredContext(0, &defc))) return false;
    void** vtI = *(void***)imm;
    void** vtD = *(void***)defc;
    uint8_t* dI = (uint8_t*)vtI[41]; uint8_t* dD = (uint8_t*)vtD[41];
    uint8_t* exFn = (uint8_t*)vtI[58]; uint8_t* finFn = (uint8_t*)vtD[114];
    const char* mode = getenv("HOOK_ONLY") ? getenv("HOOK_ONLY") : "ALL";
    bool doD = (!strcmp(mode, "ALL") || !strcmp(mode, "ONLY_DISP") || !strcmp(mode, "NO_IS"));
    bool doE = (!strcmp(mode, "ALL") || !strcmp(mode, "ONLY_EXEC"));
    bool doF = (!strcmp(mode, "ALL") || !strcmp(mode, "ONLY_FINISH"));
    if (doD) { PatchDispatchTramp(dI, (void*)&D_DispImm, (void**)&o_DispImm); o_DispDef = o_DispImm; if (dD != dI) PatchDispatchTramp(dD, (void*)&D_DispDef, (void**)&o_DispDef); }
    if (doE) PatchRawInline(exFn, (void*)&D_Exec, 21, (void**)&o_ExecImm);
    if (doF) PatchRawInline(finFn, (void*)&D_Finish, 20, (void**)&o_FinishDef);
    if (!o_DispImm) o_DispImm = (PFN_Dispatch)dI;
    if (!o_DispDef) o_DispDef = (PFN_Dispatch)dD;
    if (!o_ExecImm) o_ExecImm = (PFN_ExecCmdList)exFn;
    if (!o_FinishDef) o_FinishDef = (PFN_FinishCmdList)finFn;
    Log("Hook mode %s installed", mode);
    return true;
}

} // namespace Bridge
