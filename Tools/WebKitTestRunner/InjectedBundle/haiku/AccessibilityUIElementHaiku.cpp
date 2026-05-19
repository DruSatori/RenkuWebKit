/*
 * Copyright (C) 2024 Sony Interactive Entertainment Inc.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "AccessibilityUIElementHaiku.h"

#include <WebCore/NotImplemented.h>

namespace WTR {

Ref<AccessibilityUIElementHaiku> AccessibilityUIElementHaiku::create(PlatformUIElement element)
{
    return adoptRef(*new AccessibilityUIElementHaiku(element));
}

Ref<AccessibilityUIElementHaiku> AccessibilityUIElementHaiku::create(const AccessibilityUIElementHaiku& other)
{
    return adoptRef(*new AccessibilityUIElementHaiku(other));
}

AccessibilityUIElementHaiku::AccessibilityUIElementHaiku(PlatformUIElement element)
    : AccessibilityUIElement(element)
    , m_element(element)
{
    notImplemented();
}

AccessibilityUIElementHaiku::AccessibilityUIElementHaiku(const AccessibilityUIElementHaiku& other)
    : AccessibilityUIElement(other)
    , m_element(other.m_element)
{
    notImplemented();
}

AccessibilityUIElementHaiku::~AccessibilityUIElementHaiku()
{
    notImplemented();
}

bool AccessibilityUIElementHaiku::isValid() const
{
    return m_element;
}

bool AccessibilityUIElementHaiku::isEqual(AccessibilityUIElement*)
{
    notImplemented();
    return false;
}

Vector<RefPtr<AccessibilityUIElement>> AccessibilityUIElementHaiku::getChildren() const
{
    notImplemented();
    return { };
}

Vector<RefPtr<AccessibilityUIElement>> AccessibilityUIElementHaiku::getChildrenInRange(unsigned, unsigned) const
{
    notImplemented();
    return { };
}

unsigned AccessibilityUIElementHaiku::childrenCount()
{
    notImplemented();
    return 0;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::elementAtPoint(int, int)
{
    notImplemented();
    return nullptr;
}

unsigned AccessibilityUIElementHaiku::indexOfChild(AccessibilityUIElement*)
{
    notImplemented();
    return 0;
}


RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::childAtIndex(unsigned)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::linkedUIElementAtIndex(unsigned)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::ariaOwnsElementAtIndex(unsigned)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::ariaFlowToElementAtIndex(unsigned)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::ariaActionsElementAtIndex(unsigned)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::ariaControlsElementAtIndex(unsigned)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::disclosedRowAtIndex(unsigned)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::rowAtIndex(unsigned)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::selectedChildAtIndex(unsigned) const
{
    notImplemented();
    return nullptr;
}

unsigned AccessibilityUIElementHaiku::selectedChildrenCount() const
{
    notImplemented();
    return 0;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::selectedRowAtIndex(unsigned)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::titleUIElement()
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::parentElement()
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::disclosedByRow()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::attributesOfLinkedUIElements()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::attributesOfDocumentLinks()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::attributesOfChildren()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::allAttributes()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::stringAttributeValue(JSStringRef)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::currentStateValue() const
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::sortDirection() const
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::stringDescriptionOfAttributeValue(JSStringRef)
{
    notImplemented();
    return nullptr;
}

double AccessibilityUIElementHaiku::numberAttributeValue(JSStringRef attribute)
{
    notImplemented();
    return 0;
}

JSValueRef AccessibilityUIElementHaiku::uiElementArrayAttributeValue(JSContextRef, JSStringRef attribute)
{
    notImplemented();
    return nullptr;
}

JSValueRef AccessibilityUIElementHaiku::rowHeaders(JSContextRef)
{
    notImplemented();
    return nullptr;
}

JSValueRef AccessibilityUIElementHaiku::columnHeaders(JSContextRef)
{
    notImplemented();
    return nullptr;
}

JSValueRef AccessibilityUIElementHaiku::selectedCells(JSContextRef)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::uiElementAttributeValue(JSStringRef attribute) const
{
    notImplemented();
    return nullptr;
}

bool AccessibilityUIElementHaiku::boolAttributeValue(JSStringRef attribute)
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isAttributeSettable(JSStringRef attribute)
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isAttributeSupported(JSStringRef attribute)
{
    notImplemented();
    return false;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::parameterizedAttributeNames()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::role()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::subrole()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::roleDescription()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::computedRoleString()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::title()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::description()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::orientation() const
{
    notImplemented();
    return nullptr;
}

bool AccessibilityUIElementHaiku::isAtomicLiveRegion() const
{
    notImplemented();
    return false;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::liveRegionRelevant() const
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::liveRegionStatus() const
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::stringValue()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::language()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::helpText() const
{
    notImplemented();
    return nullptr;
}

double AccessibilityUIElementHaiku::pageX()
{
    notImplemented();
    return 0;
}

double AccessibilityUIElementHaiku::pageY()
{
    notImplemented();
    return 0;
}

double AccessibilityUIElementHaiku::x()
{
    notImplemented();
    return 0;
}

double AccessibilityUIElementHaiku::y()
{
    notImplemented();
    return 0;
}

double AccessibilityUIElementHaiku::width()
{
    notImplemented();
    return 0;
}

double AccessibilityUIElementHaiku::height()
{
    notImplemented();
    return 0;
}

double AccessibilityUIElementHaiku::clickPointX()
{
    notImplemented();
    return 0;
}

double AccessibilityUIElementHaiku::clickPointY()
{
    notImplemented();
    return 0;
}

double AccessibilityUIElementHaiku::intValue() const
{
    notImplemented();
    return 0;
}

double AccessibilityUIElementHaiku::minValue()
{
    notImplemented();
    return 0;
}

double AccessibilityUIElementHaiku::maxValue()
{
    notImplemented();
    return 0;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::valueDescription()
{
    notImplemented();
    return nullptr;
}

int AccessibilityUIElementHaiku::insertionPointLineNumber()
{
    notImplemented();
    return 0;
}

bool AccessibilityUIElementHaiku::isPressActionSupported()
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isIncrementActionSupported()
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isDecrementActionSupported()
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isBusy() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isEnabled()
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isRequired() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isFocused() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isSelected() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isSelectedOptionActive() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isExpanded() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isChecked() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isIndeterminate() const
{
    notImplemented();
    return false;
}

int AccessibilityUIElementHaiku::hierarchicalLevel() const
{
    notImplemented();
    return 0;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::speakAs()
{
    notImplemented();
    return nullptr;
}

bool AccessibilityUIElementHaiku::isGrabbed() const
{
    notImplemented();
    return false;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::ariaDropEffects() const
{
    notImplemented();
    return nullptr;
}

int AccessibilityUIElementHaiku::lineForIndex(int)
{
    notImplemented();
    return 0;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::rangeForLine(int)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::rangeForPosition(int, int)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::boundsForRange(unsigned, unsigned)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::stringForRange(unsigned, unsigned)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::attributedStringForRange(unsigned, unsigned)
{
    notImplemented();
    return nullptr;
}

bool AccessibilityUIElementHaiku::attributedStringRangeIsMisspelled(unsigned, unsigned)
{
    notImplemented();
    return false;
}

unsigned AccessibilityUIElementHaiku::uiElementCountForSearchPredicate(JSContextRef, AccessibilityUIElement*, bool, JSValueRef, JSStringRef, bool, bool)
{
    notImplemented();
    return 0;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::uiElementForSearchPredicate(JSContextRef, AccessibilityUIElement*, bool, JSValueRef, JSStringRef, bool, bool)
{
    notImplemented();
    return nullptr;
}

JSValueRef AccessibilityUIElementHaiku::uiElementsForSearchPredicate(JSContextRef, AccessibilityUIElement*, bool, JSValueRef, JSStringRef, bool, bool, unsigned)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::selectTextWithCriteria(JSContextRef, JSStringRef, JSValueRef, JSStringRef, JSStringRef)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::attributesOfColumnHeaders()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::attributesOfRowHeaders()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::attributesOfColumns()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::attributesOfRows()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::attributesOfVisibleCells()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::attributesOfHeader()
{
    notImplemented();
    return nullptr;
}

int AccessibilityUIElementHaiku::rowCount()
{
    notImplemented();
    return 0;
}

int AccessibilityUIElementHaiku::columnCount()
{
    notImplemented();
    return 0;
}

int AccessibilityUIElementHaiku::indexInTable()
{
    notImplemented();
    return 0;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::rowIndexRange()
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::columnIndexRange()
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::cellForColumnAndRow(unsigned, unsigned)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::horizontalScrollbar() const
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::verticalScrollbar() const
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::selectedTextRange()
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityTextMarkerRange> AccessibilityUIElementHaiku::intersectionWithSelectionRange()
{
    notImplemented();
    return nullptr;
}

bool AccessibilityUIElementHaiku::setSelectedTextRange(unsigned, unsigned)
{
    notImplemented();
    return false;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::textInputMarkedRange() const
{
    notImplemented();
    return nullptr;
}

void AccessibilityUIElementHaiku::increment()
{
    notImplemented();
}

void AccessibilityUIElementHaiku::decrement()
{
    notImplemented();
}

void AccessibilityUIElementHaiku::showMenu()
{
    notImplemented();
}

void AccessibilityUIElementHaiku::press()
{
    notImplemented();
}

void AccessibilityUIElementHaiku::setSelectedChild(AccessibilityUIElement* element) const
{
    notImplemented();
}

void AccessibilityUIElementHaiku::setSelectedChildAtIndex(unsigned index) const
{
    notImplemented();
}

void AccessibilityUIElementHaiku::removeSelectionAtIndex(unsigned index) const
{
    notImplemented();
}

void AccessibilityUIElementHaiku::clearSelectedChildren() const
{
    notImplemented();
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::accessibilityValue() const
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::url()
{
    notImplemented();
    return nullptr;
}

bool AccessibilityUIElementHaiku::addNotificationListener(JSContextRef, JSValueRef functionCallback)
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::removeNotificationListener()
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isFocusable() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isSelectable() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isMultiSelectable() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isVisible() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isOffScreen() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isCollapsed() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isIgnored() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isSingleLine() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isMultiLine() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::hasPopup() const
{
    notImplemented();
    return false;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::popupValue() const
{
    notImplemented();
    return nullptr;
}

void AccessibilityUIElementHaiku::takeFocus()
{
    notImplemented();
}

void AccessibilityUIElementHaiku::takeSelection()
{
    notImplemented();
}

void AccessibilityUIElementHaiku::addSelection()
{
    notImplemented();
}

void AccessibilityUIElementHaiku::removeSelection()
{
    notImplemented();
}

RefPtr<AccessibilityTextMarkerRange> AccessibilityUIElementHaiku::lineTextMarkerRangeForTextMarker(AccessibilityTextMarker*)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityTextMarkerRange> AccessibilityUIElementHaiku::textMarkerRangeForElement(AccessibilityUIElement*)
{
    notImplemented();
    return nullptr;
}

int AccessibilityUIElementHaiku::textMarkerRangeLength(AccessibilityTextMarkerRange*)
{
    notImplemented();
    return 0;
}

RefPtr<AccessibilityTextMarker> AccessibilityUIElementHaiku::previousTextMarker(AccessibilityTextMarker*)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityTextMarker> AccessibilityUIElementHaiku::nextTextMarker(AccessibilityTextMarker*)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::rectsForTextMarkerRange(AccessibilityTextMarkerRange*, JSStringRef)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::stringForTextMarkerRange(AccessibilityTextMarkerRange*)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityTextMarkerRange> AccessibilityUIElementHaiku::textMarkerRangeForMarkers(AccessibilityTextMarker*, AccessibilityTextMarker*)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityTextMarker> AccessibilityUIElementHaiku::startTextMarkerForTextMarkerRange(AccessibilityTextMarkerRange*)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityTextMarker> AccessibilityUIElementHaiku::endTextMarkerForTextMarkerRange(AccessibilityTextMarkerRange*)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityTextMarker> AccessibilityUIElementHaiku::endTextMarkerForBounds(int, int, int, int)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityTextMarker> AccessibilityUIElementHaiku::startTextMarkerForBounds(int, int, int, int)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityTextMarker> AccessibilityUIElementHaiku::textMarkerForPoint(int, int)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityUIElement> AccessibilityUIElementHaiku::accessibilityElementForTextMarker(AccessibilityTextMarker*)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::attributedStringForTextMarkerRange(AccessibilityTextMarkerRange*)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::attributedStringForTextMarkerRangeWithDidSpellCheck(AccessibilityTextMarkerRange*)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::attributedStringForTextMarkerRangeWithOptions(AccessibilityTextMarkerRange*, bool)
{
    notImplemented();
    return nullptr;
}

bool AccessibilityUIElementHaiku::attributedStringForTextMarkerRangeContainsAttribute(JSStringRef, AccessibilityTextMarkerRange*)
{
    notImplemented();
    return false;
}

int AccessibilityUIElementHaiku::indexForTextMarker(AccessibilityTextMarker*)
{
    notImplemented();
    return 0;
}

bool AccessibilityUIElementHaiku::isTextMarkerValid(AccessibilityTextMarker*)
{
    notImplemented();
    return false;
}

RefPtr<AccessibilityTextMarker> AccessibilityUIElementHaiku::textMarkerForIndex(int)
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityTextMarker> AccessibilityUIElementHaiku::startTextMarker()
{
    notImplemented();
    return nullptr;
}

RefPtr<AccessibilityTextMarker> AccessibilityUIElementHaiku::endTextMarker()
{
    notImplemented();
    return nullptr;
}

bool AccessibilityUIElementHaiku::setSelectedTextMarkerRange(AccessibilityTextMarkerRange*)
{
    notImplemented();
    return false;
}

void AccessibilityUIElementHaiku::scrollToMakeVisible()
{
    notImplemented();
}

void AccessibilityUIElementHaiku::scrollToGlobalPoint(int, int)
{
    notImplemented();
}

void AccessibilityUIElementHaiku::scrollToMakeVisibleWithSubFocus(int, int, int, int)
{
    notImplemented();
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::supportedActions() const
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::pathDescription() const
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::pathAsBounds() const
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::mathPostscriptsDescription() const
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::mathPrescriptsDescription() const
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::classList() const
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::characterAtOffset(int)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::wordAtOffset(int)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::lineAtOffset(int)
{
    notImplemented();
    return nullptr;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::sentenceAtOffset(int)
{
    notImplemented();
    return nullptr;
}

bool AccessibilityUIElementHaiku::replaceTextInRange(JSStringRef, int, int)
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::insertText(JSStringRef)
{
    notImplemented();
    return false;
}

JSRetainPtr<JSStringRef> AccessibilityUIElementHaiku::domIdentifier() const
{
    notImplemented();
    return nullptr;
}

bool AccessibilityUIElementHaiku::isInsertion() const
{
    notImplemented();
    return false;
}

bool AccessibilityUIElementHaiku::isDeletion() const
{
    notImplemented();
    return false;
}


bool AccessibilityUIElementHaiku::isFirstItemInSuggestion() const
{
    notImplemented();
    return false;
}


bool AccessibilityUIElementHaiku::isLastItemInSuggestion() const
{
    notImplemented();
    return false;
}

} // namespace WTR
