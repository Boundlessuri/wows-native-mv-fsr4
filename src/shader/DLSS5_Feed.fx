/*
 * Minimal DLSS5_Feed.fx replacement for feeding native WG TSS motion vectors.
 * Declares the guide texture names/formats and technique name that DLSS5-Feeder
 * looks up; optical-flow passes are intentionally omitted.
 *
 * RawDepth(uv) formula derived from DLSS5_Feed.fx:
 *   Copyright (c) 2026 Jean-Laurent ROUZIES (MIT License, see LICENSES/DLSS5-Feeder-LICENSE.txt)
 * Shader interface uses ReShade.fxh (ReShade, Copyright (c) Patrick Mours, BSD-3-Clause OR MIT).
 */
#include "ReShade.fxh"

#ifndef DLSS5_MV_PROVIDER
    #define DLSS5_MV_PROVIDER 5
#endif
#define DLSS5_MV_PROVIDER_NAME "NativeWG (bridge-filled)"

texture DLSS5_ColorInput : COLOR;
sampler sDLSS5_ColorInput { Texture = DLSS5_ColorInput; AddressU = Clamp; AddressV = Clamp; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };

texture DLSS5_MV    { Width = BUFFER_WIDTH; Height = BUFFER_HEIGHT; Format = RG16F; };
texture DLSS5_Depth { Width = BUFFER_WIDTH; Height = BUFFER_HEIGHT; Format = R32F;  };
texture DLSS5_Mask  { Width = BUFFER_WIDTH; Height = BUFFER_HEIGHT; Format = R8;    };
sampler sDLSS5_MV    { Texture = DLSS5_MV;    MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
sampler sDLSS5_Depth { Texture = DLSS5_Depth; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
sampler sDLSS5_Mask  { Texture = DLSS5_Mask;  MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };

uniform int MV_PROVIDER_INFO <
    ui_type = "radio";
    ui_label = " ";
    ui_text = "Motion vector provider: " DLSS5_MV_PROVIDER_NAME "\n";
>;

float RawDepth(float2 uv)
{
    // Raw hardware depth, exactly as the game wrote it -- the same orientation/offset
    // corrections ReShade.fxh applies in GetLinearizedDepth(), minus the linearisation
    // (DLSS must receive the raw values; the add-on tells it whether the range is reversed).
    float2 t = uv;
#if RESHADE_DEPTH_INPUT_IS_UPSIDE_DOWN
    t.y = 1.0 - t.y;
#endif
    t.x /= RESHADE_DEPTH_INPUT_X_SCALE;
    t.y /= RESHADE_DEPTH_INPUT_Y_SCALE;
#if RESHADE_DEPTH_INPUT_X_PIXEL_OFFSET
    t.x -= RESHADE_DEPTH_INPUT_X_PIXEL_OFFSET * BUFFER_RCP_WIDTH;
#else
    t.x -= RESHADE_DEPTH_INPUT_X_OFFSET / 2.000000001;
#endif
#if RESHADE_DEPTH_INPUT_Y_PIXEL_OFFSET
    t.y += RESHADE_DEPTH_INPUT_Y_PIXEL_OFFSET * BUFFER_RCP_HEIGHT;
#else
    t.y += RESHADE_DEPTH_INPUT_Y_OFFSET / 2.000000001;
#endif
    return tex2Dlod(ReShade::DepthBuffer, float4(t, 0.0, 0.0)).x;
}

void PS_NativeFeedGuides(float4 vpos : SV_Position, float2 uv : TEXCOORD,
                         out float2 mv : SV_Target0, out float mask : SV_Target1, out float depth : SV_Target2)
{
    mv = float2(0.0, 0.0);
    mask = 0.0;
    depth = RawDepth(uv);
}

technique DLSS5_Feed < ui_tooltip = "Native WG TSS MV feed (lightweight guide pass)"; >
{
    pass Guides { VertexShader = PostProcessVS; PixelShader = PS_NativeFeedGuides; RenderTarget0 = DLSS5_MV; RenderTarget1 = DLSS5_Mask; RenderTarget2 = DLSS5_Depth; }
}
