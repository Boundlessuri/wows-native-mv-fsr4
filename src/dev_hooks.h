#pragma once
#include <windows.h>
#include <d3d11.h>
#include <cstdint>
#include <cstring>

namespace DevHooks {
// Callbacks return true if they supplied replacement params to pass to original.
typedef bool (WINAPI *CreateTexFilter)(const D3D11_TEXTURE2D_DESC* in, D3D11_TEXTURE2D_DESC* out);
typedef bool (WINAPI *RSSetVPFilter)(UINT n, const D3D11_VIEWPORT* in, D3D11_VIEWPORT* out);

static CreateTexFilter g_ctFilter = nullptr;
static RSSetVPFilter g_vpFilter = nullptr;
typedef HRESULT (WINAPI *PFN_CreateTex)(void*, const D3D11_TEXTURE2D_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);
typedef void (WINAPI *PFN_RSSetVP)(ID3D11DeviceContext*, UINT, const D3D11_VIEWPORT*);
static PFN_CreateTex o_CreateTex = nullptr;

static PFN_RSSetVP o_RSSetVP = nullptr;

static bool PatchDispatch(uint8_t* fn, void* detour, void** origOut) {
    int steal = 14, callOff = 7;
    if (fn[callOff] != 0xE8) return false;
    int32_t rel = *(int32_t*)(fn + callOff + 1); uint64_t callAbs = (uint64_t)(fn + callOff + 5 + rel);
    uint8_t buf[64]; int n = 0; memcpy(buf, fn, callOff); n += callOff;
    buf[n++] = 0x48; buf[n++] = 0xB8; memcpy(buf + n, &callAbs, 8); n += 8; buf[n++] = 0xFF; buf[n++] = 0xD0;
    if (callOff + 5 < steal) { memcpy(buf + n, fn + callOff + 5, steal - (callOff + 5)); n += steal - (callOff + 5); }
    buf[n++] = 0x48; buf[n++] = 0xB8; uint64_t ret = (uint64_t)(fn + steal); memcpy(buf + n, &ret, 8); n += 8; buf[n++] = 0xFF; buf[n++] = 0xE0;
    uint8_t* tramp = (uint8_t*)VirtualAlloc(NULL, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return false;
    memcpy(tramp, buf, n); FlushInstructionCache(GetCurrentProcess(), tramp, n);
    DWORD op = 0; if (!VirtualProtect(fn, steal, PAGE_EXECUTE_READWRITE, &op)) return false;
    uint8_t p[14] = {0x48,0xB8,0,0,0,0,0,0,0,0,0xFF,0xE0,0x90,0x90}; uint64_t da = (uint64_t)detour; memcpy(p + 2, &da, 8);
    memcpy(fn, p, steal); VirtualProtect(fn, steal, op, &op); FlushInstructionCache(GetCurrentProcess(), fn, steal);
    *origOut = tramp; return true;
}

static bool PatchRawSteal(uint8_t* fn, void* detour, int steal, void** origOut) {
    for (int i = 0; i < steal; i++) { uint8_t b = fn[i]; if (b == 0xE8 || b == 0xE9 || b == 0xEB) return false; }
    uint8_t* tramp = (uint8_t*)VirtualAlloc(NULL, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return false;
    memcpy(tramp, fn, steal);
    uint64_t retAddr = (uint64_t)(fn + steal); int n = steal;
    tramp[n++] = 0x48; tramp[n++] = 0xB8; memcpy(tramp + n, &retAddr, 8); n += 8; tramp[n++] = 0xFF; tramp[n++] = 0xE0;
    FlushInstructionCache(GetCurrentProcess(), tramp, n);
    DWORD op = 0; if (!VirtualProtect(fn, steal, PAGE_EXECUTE_READWRITE, &op)) return false;
    uint8_t p[14] = {0x48,0xB8,0,0,0,0,0,0,0,0,0xFF,0xE0,0x90,0x90}; uint64_t da = (uint64_t)detour; memcpy(p + 2, &da, 8);
    memcpy(fn, p, steal); VirtualProtect(fn, steal, op, &op); FlushInstructionCache(GetCurrentProcess(), fn, steal);
    *origOut = tramp; return true;
}

// Pure prologue (no E8/E9/EB/rel branches) - for RSSetViewports 20 bytes verified
static bool PatchRaw20(uint8_t* fn, void* detour, void** origOut) {
    for (int i = 0; i < 20; i++) { uint8_t b = fn[i]; if (b == 0xE8 || b == 0xE9 || b == 0xEB) return false; }
    uint8_t* tramp = (uint8_t*)VirtualAlloc(NULL, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return false;
    memcpy(tramp, fn, 20);
    uint64_t retAddr = (uint64_t)(fn + 20); int n = 20;
    tramp[n++] = 0x48; tramp[n++] = 0xB8; memcpy(tramp + n, &retAddr, 8); n += 8; tramp[n++] = 0xFF; tramp[n++] = 0xE0;
    FlushInstructionCache(GetCurrentProcess(), tramp, n);
    DWORD op = 0; if (!VirtualProtect(fn, 20, PAGE_EXECUTE_READWRITE, &op)) return false;
    uint8_t p[14] = {0x48,0xB8,0,0,0,0,0,0,0,0,0xFF,0xE0,0x90,0x90}; uint64_t da = (uint64_t)detour; memcpy(p + 2, &da, 8);
    memcpy(fn, p, 20); VirtualProtect(fn, 20, op, &op); FlushInstructionCache(GetCurrentProcess(), fn, 20);
    *origOut = tramp; return true;
}

__declspec(noinline) static HRESULT WINAPI D_CreateTex(void* self, const D3D11_TEXTURE2D_DESC* pd, const D3D11_SUBRESOURCE_DATA* pi, ID3D11Texture2D** out) {
    D3D11_TEXTURE2D_DESC tmp = {};
    if (g_ctFilter && pd && g_ctFilter(pd, &tmp)) return o_CreateTex(self, &tmp, pi, out);
    return o_CreateTex(self, pd, pi, out);
}
static void WINAPI D_RSSetVP(ID3D11DeviceContext* ctx, UINT n, const D3D11_VIEWPORT* pv) {
    D3D11_VIEWPORT tmp[16];
    if (pv && n > 0 && n <= 16 && g_vpFilter) {
        memcpy(tmp, pv, sizeof(D3D11_VIEWPORT) * n);
        if (g_vpFilter(n, pv, tmp)) { o_RSSetVP(ctx, n, tmp); return; }
    }
    o_RSSetVP(ctx, n, pv);
}

// Install on real ID3D11Device (not WARP-only; hooks shared d3d11 function code)
static bool InstallDeviceHooks(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    void** vtD = *(void***)dev;
    uint8_t* fCT = (uint8_t*)vtD[5];  // CreateTexture2D = 5
    if (!o_CreateTex) {
        if (!PatchRawSteal(fCT, (void*)&D_CreateTex, 15, (void**)&o_CreateTex)) return false;
    }
    if (ctx && !o_RSSetVP) {
        void** vtC = *(void***)ctx;
        uint8_t* fVP = (uint8_t*)vtC[44]; // RSSetViewports = 44
        if (!PatchRawSteal(fVP, (void*)&D_RSSetVP, 20, (void**)&o_RSSetVP)) return false;
    }
    return true;
}
} // namespace DevHooks
