// Diagnostics: finds text cut off by its frame at every interface scale and text size
// (OPENREC_LAYOUT_CHECK=<folder>; see layout_check.cpp).
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

bool LayoutCheckActive();
void LayoutCheckInit();                 // once, after the window exists
void LayoutCheckBeforeFrame();          // before building the interface
void LayoutCheckAfterRender(ID3D11DeviceContext* ctx, ID3D11Texture2D* backBuffer);   // after drawing, before Present
