#pragma once
// Minimal ABI-compatible declarations for OptiScaler's exported NVSDK_NGX_D3D12 interface.
// No NVIDIA proprietary SDK headers required.
#include <cstdint>

struct NVSDK_NGX_Handle;
enum class NVSDK_NGX_Feature : int { SuperSampling = 1 };
enum class NVSDK_NGX_Version : int { API = 0x00000100 }; // unused sentinel; pass raw version below

typedef int NVSDK_NGX_Result_Code;
static const int NGX_RESULT_SUCCESS = 1;

// Exact vtable layout of NVSDK_NGX_Parameter (Set x8, Get x8, Reset)
struct NVSDK_NGX_Parameter {
    virtual void Set(const char*, unsigned long long) = 0;
    virtual void Set(const char*, float) = 0;
    virtual void Set(const char*, double) = 0;
    virtual void Set(const char*, unsigned int) = 0;
    virtual void Set(const char*, int) = 0;
    virtual void Set(const char*, struct ID3D11Resource*) = 0;
    virtual void Set(const char*, struct ID3D12Resource*) = 0;
    virtual void Set(const char*, void*) = 0;

    virtual int Get(const char*, unsigned long long*) const = 0;
    virtual int Get(const char*, float*) const = 0;
    virtual int Get(const char*, double*) const = 0;
    virtual int Get(const char*, unsigned int*) const = 0;
    virtual int Get(const char*, int*) const = 0;
    virtual int Get(const char*, struct ID3D11Resource**) const = 0;
    virtual int Get(const char*, struct ID3D12Resource**) const = 0;
    virtual int Get(const char*, void**) const = 0;

    virtual void Reset() = 0;
};
