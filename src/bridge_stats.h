#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <cstdint>

struct BridgeStats {
    volatile LONG tssFrames;
    volatile LONG bridgedBatches;
    volatile LONG errors;
    volatile LONG64 lastBatchSeq;
    volatile LONG featureReady;
};
