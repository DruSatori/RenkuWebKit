// Copyright (c) 2026 Dru Satori @ Druware Software Designs
// SPDX-License-Identifier: MIT
// License text: RENKU-LICENSE.md at the repository root.

// Probe for the app_server bug behind "content after mix-blend-mode vanishes": a clip set and popped
// inside a BView::BeginLayer layer keeps clipping later drawing in that layer, because
// CanvasCallbacks::PopState (src/servers/app/ServerPicture.cpp) does not call UpdateCurrentDrawingRegion().
// Build in the guest: g++ layerclip-probe.cpp -o probe -lbe; "./probe 0" prints after-pop 00000000 (bug),
// "./probe 1" (ClipToInverseRect(BRect()) after PopState forces the update) prints ff00ff00.
#include <Application.h>
#include <Bitmap.h>
#include <View.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint32 px(BBitmap* b, int x, int y) { return ((uint32*)((uint8*)b->Bits() + y * b->BytesPerRow()))[x]; }
int main(int argc, char** argv)
{
	BApplication app("application/x-vnd.lt2");
	int fix = argc > 1 ? atoi(argv[1]) : 0;
	BBitmap* b = new BBitmap(BRect(0, 0, 199, 99), B_RGBA32, true);
	BView* v = new BView(b->Bounds(), "v", 0, 0);
	b->AddChild(v);
	b->Lock();
	memset(b->Bits(), 0, b->BitsLength());
	v->SetDrawingMode(B_OP_ALPHA);
	v->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
	v->BeginLayer(255);
	v->PushState();
	v->ClipToRect(BRect(0, 0, 49, 49));
	v->SetHighColor(255, 0, 0, 255);
	v->FillRect(BRect(10, 10, 30, 30));
	v->PopState();
	if (fix) v->ClipToInverseRect(BRect());
	v->SetHighColor(0, 255, 0, 255);
	v->FillRect(BRect(100, 10, 120, 30));
	v->EndLayer();
	v->Sync();
	printf("fix %d: inside %08x  after-pop %08x\n", fix, px(b, 20, 20), px(b, 110, 20));
	return 0;
}
