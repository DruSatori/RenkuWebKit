/*
 * Copyright (C) 2019, 2024 Haiku Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "WebEventFactory.h"

#include "WebEventModifier.h"

#include "WebCore/PlatformKeyboardEvent.h"
#include <WebCore/IntPoint.h>
#include <wtf/MonotonicTime.h>

#include <AppDefs.h>
#include <InterfaceDefs.h>
#include <Message.h>
#include <UnicodeChar.h>
#include <View.h>

namespace WebKit {
using namespace WebCore;

int32_t WebEventFactory::currentMouseButtons = 0;
WebMouseEventButton WebEventFactory::currentMouseButton = WebMouseEventButton::None;

WebMouseEventInit WebEventFactory::createWebMouseEvent(const BMessage* message)
{
    WebEventType type;
    switch (message->what) {
    case B_MOUSE_DOWN:
        type = WebEventType::MouseDown;
        break;
    case B_MOUSE_UP:
        type = WebEventType::MouseUp;
        break;
    case B_MOUSE_MOVED:
        type = WebEventType::MouseMove;
        break;
    default:
        ASSERT_NOT_REACHED();
    }

    int32_t previousMouseButtons = currentMouseButtons;
    message->FindInt32("buttons", &currentMouseButtons);

    // It doesn't appear that the message we receive indicates which mouse
    // button was pressed to trigger the event, so we need to calculate it
    // manually.
    WebMouseEventButton button = WebMouseEventButton::None;
    if (type != WebEventType::MouseMove) {
        int32_t changedButtons = previousMouseButtons ^ currentMouseButtons;
        if (changedButtons & B_TERTIARY_MOUSE_BUTTON)
            button = WebMouseEventButton::Middle;
        if (changedButtons & B_SECONDARY_MOUSE_BUTTON)
            button = WebMouseEventButton::Right;
        if (changedButtons & B_PRIMARY_MOUSE_BUTTON)
            button = WebMouseEventButton::Left;

        // Store the current button for MouseMove events
        if (type == WebEventType::MouseDown)
            currentMouseButton = button;
        else if (type == WebEventType::MouseUp)
            currentMouseButton = WebMouseEventButton::None;
    } else {
        button = currentMouseButton;
    }

    OptionSet<WebEventModifier> modifiers;
    int32 nativeModifiers;
    message->FindInt32("modifiers", &nativeModifiers);
    if (nativeModifiers & B_SHIFT_KEY)
        modifiers.add(WebEventModifier::ShiftKey);
    if (nativeModifiers & B_CONTROL_KEY)
        modifiers.add(WebEventModifier::ControlKey);
    if (nativeModifiers & B_COMMAND_KEY)
        modifiers.add(WebEventModifier::AltKey);
    if (nativeModifiers & B_OPTION_KEY)
        modifiers.add(WebEventModifier::MetaKey);
    if (nativeModifiers & B_CAPS_LOCK)
        modifiers.add(WebEventModifier::CapsLockKey);

    BPoint globalPosition;
    message->FindPoint("screen_where", &globalPosition);

    BPoint viewPosition;
    message->FindPoint("be:view_where", &viewPosition);

    int32 clickCount;
    message->FindInt32("clicks", &clickCount);

    int32 deltaX;
    int32 deltaY;
    if (message->FindInt32("be:delta_x", &deltaX) != B_OK)
        deltaX = 0;
    if (message->FindInt32("be:delta_y", &deltaY) != B_OK)
        deltaY = 0;

    return { {type, modifiers, MonotonicTime::now()},
		{
        .button = button,
        .buttons = currentMouseButtons,
        .position = IntPoint(viewPosition),
        .globalPosition = IntPoint(globalPosition),
        .deltaX = deltaX,
        .deltaY = deltaY,
        .deltaZ = 0,
        .clickCount = clickCount,
        .force = 0,
        .inputSource = WebEventInputSource::UserDriven
		}
    };
}

WebKeyboardEventInit WebEventFactory::createWebKeyboardEvent(const BMessage* message)
{  
    int32 nativeVirtualKeyCode;
    int32 nativeModifiers;
    int32 rawChar;
    bool autorepeat;
    const char* bytes;
    status_t status = B_OK;
    message->FindInt32("key", &nativeVirtualKeyCode);
    message->FindInt32("modifiers", &nativeModifiers);
    message->FindBool("be:key_repeat", &autorepeat);
    status = message->FindInt32("raw_char", &rawChar);
    if (status != B_OK)
        rawChar = 0;
    status = message->FindString("bytes", &bytes);
    if (status != B_OK)
        bytes = "";

    OptionSet<WebEventModifier> modifiers;
    if (nativeModifiers & B_SHIFT_KEY)
        modifiers.add(WebEventModifier::ShiftKey);
    if (nativeModifiers & B_COMMAND_KEY)
        modifiers.add(WebEventModifier::AltKey);
    if (nativeModifiers & B_CONTROL_KEY)
        modifiers.add(WebEventModifier::ControlKey);
    if (nativeModifiers & B_OPTION_KEY)
        modifiers.add(WebEventModifier::MetaKey);
    if (nativeModifiers & B_CAPS_LOCK)
        modifiers.add(WebEventModifier::CapsLockKey);

    auto messageType = message->what;
    WebEventType type;
    if (messageType == B_KEY_UP || messageType == B_UNMAPPED_KEY_UP) {
        type = WebEventType::KeyUp;
    }  else if (messageType == B_UNMAPPED_KEY_DOWN || messageType == B_KEY_DOWN) {
        // Determine if the key produces a printable character using the full
        // UTF-8 sequence from the message.
        bool isPrintable = !BUnicodeChar::IsControl(BUnicodeChar::FromUTF8(bytes));
        type = isPrintable ? WebEventType::Char : WebEventType::RawKeyDown;
    } else {
        WTF_UNREACHABLE();
    }
    return {
        { type, modifiers, MonotonicTime::now() }, //WebEvent
		{
        String::fromUTF8(bytes), // text
        String::fromUTF8(bytes), // unmodifiedText
        PlatformKeyboardEvent::KeyValueForKeyEvent(bytes, nativeVirtualKeyCode), // key
        PlatformKeyboardEvent::KeyCodeForKeyEvent(nativeVirtualKeyCode), // code
        PlatformKeyboardEvent::keyIdentifierForHaikuKeyCode(bytes[0], nativeVirtualKeyCode), // Keyidentifier
        PlatformKeyboardEvent::windowsKeyCodeForKeyEvent(bytes[0], nativeVirtualKeyCode), // windowsVirtualKeyCode
        nativeVirtualKeyCode, // nativeVirtualKeyCode
        0,
        autorepeat,
        false, // isKeypad
        false}
	};	// isSystemKey
}

WebWheelEventInit WebEventFactory::createWebWheelEvent(const BMessage* message)
{
    // Is there any purpose to adding current modifiers to this message?
    OptionSet<WebEventModifier> modifiers;

    float wheelDeltaX = 0;
    float wheelDeltaY = 0;

    message->FindFloat("be:wheel_delta_x", &wheelDeltaX);
    message->FindFloat("be:wheel_delta_y", &wheelDeltaY);
    // should roughly match what BScrollview does...
    font_height fontHeight;
    be_plain_font->GetHeight(&fontHeight);
    float lineHeight = (fontHeight.ascent + fontHeight.descent) * -1.33;
    wheelDeltaY *= lineHeight; // what is this? natural scrolling? :(

    // Get cursor position from message
    BPoint where;
    message->FindPoint("be:view_where", &where);

	BPoint globalWhere;
	message->FindPoint("screen_where", &globalWhere);

    return {
        { WebEventType::Wheel, modifiers, MonotonicTime::now()}, {
        IntPoint(where.x, where.y), // current position
        IntPoint(globalWhere.x, globalWhere.y), // globalPosition
        FloatSize(wheelDeltaX, wheelDeltaY), //delta
        FloatSize(0,0),// wheelticks
        WebWheelEvent::Granularity::ScrollByPixelWheelEvent// granularity
																 }
	};
}

}
