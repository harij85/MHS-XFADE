#pragma once

// XmlTree — a minimal XML reader for Ableton Live set files (host-side, offline).
//
// Live stores a set as gzipped XML whose data sits almost entirely in attributes
// (`<Tempo Value="130" />`). This reader builds a small element tree: names, attributes (entities
// decoded) and child elements. Text content, comments, processing instructions, DOCTYPE and CDATA are
// skipped; XFADE never needs them. It is deliberately not a validating parser: it accepts what Live
// writes and throws std::runtime_error on anything it cannot structure (unclosed or mismatched tags).
//
// Not real-time safe (allocates freely). Used only by tools.

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xfade::setmap {

struct XmlElement {
    std::string name;
    std::vector<std::pair<std::string, std::string>> attributes;
    std::vector<std::unique_ptr<XmlElement>> children;
    XmlElement* parent = nullptr;

    // Attribute value, or `fallback` when absent.
    std::string attribute(std::string_view key, std::string_view fallback = {}) const;
    bool has_attribute(std::string_view key) const;

    // First direct child with this name, or nullptr.
    const XmlElement* child(std::string_view child_name) const;
    // Follows a path of direct children ("Name/EffectiveName"), or nullptr if any step is missing.
    const XmlElement* path(std::string_view slash_path) const;
    // `Value` attribute of the element at `slash_path`, or `fallback`.
    std::string value_at(std::string_view slash_path, std::string_view fallback = {}) const;

    // Nearest ancestor with this name, or nullptr.
    const XmlElement* ancestor(std::string_view ancestor_name) const;
};

// Parses a whole document; returns its root element. Throws std::runtime_error on malformed input.
std::unique_ptr<XmlElement> parse_xml(std::string_view text);

// Calls visit(const XmlElement&) for every element in document order (pre-order, depth first).
template <typename Visit>
void for_each_element(const XmlElement& root, Visit&& visit) {
    std::vector<const XmlElement*> stack{&root};
    while (!stack.empty()) {
        const XmlElement* e = stack.back();
        stack.pop_back();
        visit(*e);
        for (auto it = e->children.rbegin(); it != e->children.rend(); ++it) stack.push_back(it->get());
    }
}

} // namespace xfade::setmap
