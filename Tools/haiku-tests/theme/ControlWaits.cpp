/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 */

// The controls that RenderThemeHaiku draws, as it draws them, with and without viewForControl(): the same pixels? And how long does each take?
// In all states, at 100 and 200 %, moved, turned, and under a clip. On Haiku: g++ -std=c++20 -O2 ControlWaits.cpp -lbe -o ControlWaits && ./ControlWaits
#include <Application.h>
#include <Bitmap.h>
#include <ControlLook.h>
#include <Font.h>
#include <InterfaceDefs.h>
#include <Shape.h>
#include <View.h>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

static const int width = 220, height = 120;

// As in RenderThemeHaiku.cpp.
static void prepare(BView* view, uint32 flags)
{
    view->SetDrawingMode(B_OP_ALPHA);
    if (flags & (BControlLook::B_ACTIVATED | BControlLook::B_PARTIALLY_ACTIVATED | BControlLook::B_CLICKED))
        view->SetFont(be_plain_font);
}

struct Control {
    const char* name;
    std::function<void(BView*, BRect, uint32)> draw;
};

int main()
{
    BApplication application("application/x-vnd.RenkuOS-control-waits");
    BBitmap bitmap(BRect(0, 0, width - 1, height - 1), B_RGBA32, true);
    auto* view = new BView(bitmap.Bounds(), "", 0, 0);
    bitmap.AddChild(view);
    bitmap.Lock();
    view->SetDrawingMode(B_OP_ALPHA); // As GraphicsContextHaiku's constructor.
    view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);

    const rgb_color base = ui_color(B_CONTROL_BACKGROUND_COLOR);
    const std::vector<Control> controls = {
        { "check box", [&](BView* v, BRect r, uint32 f) { be_control_look->DrawCheckBox(v, r, v->Bounds(), base, f); } },
        { "radio button", [&](BView* v, BRect r, uint32 f) { be_control_look->DrawRadioButton(v, r, v->Bounds(), base, f); } },
        { "text field", [&](BView* v, BRect r, uint32 f) { v->PushState(); be_control_look->DrawTextControlBorder(v, r, v->Bounds(), base, f); v->PopState(); } },
        { "menu list", [&](BView* v, BRect r, uint32 f) { v->PushState(); be_control_look->DrawMenuFieldFrame(v, r, v->Bounds(), base, base, f); be_control_look->DrawMenuFieldBackground(v, r, v->Bounds(), base, true, f); v->PopState(); } },
        { "button", [&](BView* v, BRect r, uint32 f) { be_control_look->DrawButtonFrame(v, r, v->Bounds(), base, v->ViewColor(), f); be_control_look->DrawButtonBackground(v, r, v->Bounds(), base, f); } },
        { "color well", [&](BView* v, BRect r, uint32 f) { v->PushState(); be_control_look->DrawButtonFrame(v, r, v->Bounds(), base, v->ViewColor(), f); v->PopState(); } },
        { "slider bar", [&](BView* v, BRect r, uint32 f) { be_control_look->DrawSliderBar(v, r, v->Bounds(), base, base, f, B_HORIZONTAL); } },
        { "slider thumb", [&](BView* v, BRect r, uint32 f) { be_control_look->DrawSliderThumb(v, r, v->Bounds(), base, f, B_HORIZONTAL); } },
    };
    struct Place { const char* name; BAffineTransform transform; bool isClipped; };
    BAffineTransform moved, twice, turned, fraction;
    moved.TranslateBy(31, 17);
    twice.ScaleBy(2);
    turned.RotateBy(BPoint(60, 40), 0.3);
    fraction.TranslateBy(3.4, 2.7);
    fraction.ScaleBy(1.25);
    const Place places[] = { { "100 %", { }, false }, { "moved", moved, false }, { "200 %", twice, false }, { "125 %, between pixels", fraction, false }, { "turned", turned, false }, { "clipped", moved, true } };
    const uint32 bits[] = { BControlLook::B_DISABLED, BControlLook::B_FOCUSED, BControlLook::B_CLICKED, BControlLook::B_ACTIVATED, BControlLook::B_HOVER, BControlLook::B_PARTIALLY_ACTIVATED, BControlLook::B_DEFAULT_BUTTON };

    auto paint = [&](const Control& control, const Place& place, uint32 flags, BRect rect, bool isPrepared) {
        // What WebKit does around a control. The PopState() is what makes BView forget.
        view->PushState();
        view->SetTransform(place.transform);
        if (place.isClipped) {
            BShape shape;
            shape.MoveTo(BPoint(12, 0));
            shape.LineTo(BPoint(90, 6));
            shape.LineTo(BPoint(70, 26));
            shape.LineTo(BPoint(0, 18));
            shape.Close();
            view->ClipToShape(&shape);
        }
        view->PushState();
        view->PopState();
        if (isPrepared)
            prepare(view, flags);
        control.draw(view, rect, flags);
        view->PopState();
    };
    auto pixels = [&](auto&&... arguments) {
        view->Sync();
        auto* bytes = static_cast<uint8*>(bitmap.Bits());
        for (int32 i = 0; i < bitmap.BitsLength(); i++)
            bytes[i] = i % 4 == 3 ? (i / 40 % 3) * 127 : (i * 7 / 4) % 128; // Opaque, half and not at all, with colors.
        paint(arguments...);
        view->Sync();
        return std::vector<uint8>(bytes, bytes + bitmap.BitsLength());
    };

    int cases = 0, different = 0;
    for (auto& control : controls) {
        int before = different, drawn = 0;
        for (auto& place : places) {
            for (uint32 set = 0; set < 1u << std::size(bits); set++) {
                uint32 flags = BControlLook::B_BLEND_FRAME;
                for (size_t i = 0; i < std::size(bits); i++)
                    flags |= set >> i & 1 ? bits[i] : 0;
                for (BRect rect : { BRect(4, 4, 17, 17), BRect(5, 3, 84, 25) }) {
                    auto plain = pixels(control, place, flags, rect, false), prepared = pixels(control, place, flags, rect, true);
                    cases++;
                    drawn++;
                    if (plain != prepared && different++ < 5)
                        printf("  DIFFERENT: %s, %s, flags %#x\n", control.name, place.name, (unsigned)flags);
                }
            }
        }
        double times[2][2];
        for (int marked = 0; marked < 2; marked++) {
            for (int isPrepared = 0; isPrepared < 2; isPrepared++) {
                uint32 flags = BControlLook::B_BLEND_FRAME | (marked ? BControlLook::B_ACTIVATED : 0);
                view->Sync();
                bigtime_t start = system_time();
                for (int i = 0; i < 2000; i++)
                    paint(control, places[1], flags, BRect(4, 4, 17, 17), isPrepared);
                view->Sync();
                times[marked][isPrepared] = (system_time() - start) / 2000.;
            }
        }
        printf("%-13s %4d drawn, %d different; each %5.1f us before, %5.1f us now; activated %5.1f, %5.1f\n", control.name, drawn, different - before, times[0][0], times[0][1], times[1][0], times[1][1]);
    }
    printf("%s: %d of %d different\n", different ? "FAILED" : "PASSED", different, cases);
    return !!different;
}
