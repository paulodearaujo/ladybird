/*
 * Copyright (c) 2023, the SerenityOS developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWeb/DOM/ShadowRoot.h>
#include <LibWeb/HTML/HTMLDetailsElement.h>
#include <LibWeb/HTML/HTMLSummaryElement.h>

namespace Web::HTML {

// https://html.spec.whatwg.org/multipage/interactive-elements.html#summary-for-its-parent-details
GC::Ptr<HTMLDetailsElement const> HTMLSummaryElement::associated_details_element() const
{
    if (auto const* parent = as_if<HTMLDetailsElement>(parent_element().ptr()); parent && parent->first_child_of_type<HTMLSummaryElement>() == this)
        return parent;

    // The user agent's default summary controls its shadow host even though it isn't an authored child.
    if (auto const* shadow_root = as_if<DOM::ShadowRoot>(root()); shadow_root && shadow_root->is_user_agent_internal()) {
        if (auto const* details = as_if<HTMLDetailsElement>(shadow_root->host()); details && details->is_default_summary(*this))
            return details;
    }

    return nullptr;
}

HTMLSummaryElement::HTMLSummaryElement(DOM::VtableProbe probe)
    : HTMLElement(probe)
{
}

bool HTMLSummaryElement::has_activation_behavior() const
{
    return true;
}

void HTMLSummaryElement::activation_behavior(DOM::Event const&)
{
    // The activation behavior of summary elements is to run the following steps:

    // 1. If this summary element is not the summary for its parent details, then return.
    // 2. Let parent be this summary element's parent.
    auto* parent = const_cast<HTMLDetailsElement*>(associated_details_element().ptr());
    if (!parent)
        return;

    // 3. If the open attribute is present on parent, then remove it. Otherwise, set parent's open attribute to the empty string.
    if (parent->has_attribute(HTML::AttributeNames::open))
        parent->remove_attribute(HTML::AttributeNames::open);
    else
        parent->set_attribute_value(HTML::AttributeNames::open, Utf16String {});
}

bool HTMLSummaryElement::is_summary_for_its_parent_details() const
{
    return associated_details_element() != nullptr;
}

// https://html.spec.whatwg.org/multipage/interaction.html#the-tabindex-attribute:the-summary-element
bool HTMLSummaryElement::is_focusable() const
{
    // summary elements that are the first summary element child of a details element
    return (Base::is_focusable() || is_summary_for_its_parent_details())
        && meets_focusable_area_rendering_requirements();
}

}
