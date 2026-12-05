#include "xml_tree.hpp"

#include <cstdint>
#include <stdexcept>

namespace xfade::setmap {

std::string XmlElement::attribute(std::string_view key, std::string_view fallback) const {
    for (const auto& [k, v] : attributes)
        if (k == key) return v;
    return std::string(fallback);
}

bool XmlElement::has_attribute(std::string_view key) const {
    for (const auto& kv : attributes)
        if (kv.first == key) return true;
    return false;
}

const XmlElement* XmlElement::child(std::string_view child_name) const {
    for (const auto& c : children)
        if (c->name == child_name) return c.get();
    return nullptr;
}

const XmlElement* XmlElement::path(std::string_view slash_path) const {
    const XmlElement* e = this;
    while (e && !slash_path.empty()) {
        const auto slash = slash_path.find('/');
        e = e->child(slash_path.substr(0, slash));
        slash_path = slash == std::string_view::npos ? std::string_view{} : slash_path.substr(slash + 1);
    }
    return e;
}

std::string XmlElement::value_at(std::string_view slash_path, std::string_view fallback) const {
    const XmlElement* e = path(slash_path);
    return e && e->has_attribute("Value") ? e->attribute("Value") : std::string(fallback);
}

const XmlElement* XmlElement::ancestor(std::string_view ancestor_name) const {
    for (const XmlElement* e = parent; e; e = e->parent)
        if (e->name == ancestor_name) return e;
    return nullptr;
}

namespace {

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// Decodes the five predefined entities and numeric character references; anything else is kept as is.
std::string decode_entities(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] != '&') {
            out += raw[i];
            continue;
        }
        const auto end = raw.find(';', i);
        if (end == std::string_view::npos) {
            out += raw.substr(i);
            break;
        }
        const auto entity = raw.substr(i + 1, end - i - 1);
        if (entity == "amp") out += '&';
        else if (entity == "lt") out += '<';
        else if (entity == "gt") out += '>';
        else if (entity == "quot") out += '"';
        else if (entity == "apos") out += '\'';
        else if (!entity.empty() && entity[0] == '#') {
            try {
                const bool hex = entity.size() > 1 && (entity[1] == 'x' || entity[1] == 'X');
                append_utf8(out, static_cast<std::uint32_t>(
                                     std::stoul(std::string(entity.substr(hex ? 2 : 1)), nullptr, hex ? 16 : 10)));
            } catch (const std::exception&) {
                out += raw.substr(i, end - i + 1);
            }
        } else {
            out += raw.substr(i, end - i + 1);
        }
        i = end;
    }
    return out;
}

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool is_name_char(char c) { return !is_space(c) && c != '=' && c != '>' && c != '/' && c != '<' && c != '"' && c != '\''; }

class Parser {
public:
    explicit Parser(std::string_view text) : s_(text) {}

    std::unique_ptr<XmlElement> run() {
        std::unique_ptr<XmlElement> root;
        XmlElement* current = nullptr;
        while (i_ < s_.size()) {
            if (s_[i_] != '<') { // text content: skipped
                ++i_;
                continue;
            }
            if (starts_with("<!--")) { skip_past("-->"); continue; }
            if (starts_with("<![CDATA[")) { skip_past("]]>"); continue; }
            if (starts_with("<?")) { skip_past("?>"); continue; }
            if (starts_with("<!")) { skip_past(">"); continue; }
            if (starts_with("</")) {
                i_ += 2;
                const std::string name = read_name();
                skip_past(">");
                if (!current || current->name != name) fail("mismatched closing tag </" + name + ">");
                current = current->parent;
                continue;
            }
            ++i_; // '<'
            auto element = std::make_unique<XmlElement>();
            element->name = read_name();
            if (element->name.empty()) fail("empty element name");
            bool self_closing = false;
            for (;;) {
                skip_space();
                if (i_ >= s_.size()) fail("unterminated tag <" + element->name + ">");
                if (s_[i_] == '>') { ++i_; break; }
                if (starts_with("/>")) { i_ += 2; self_closing = true; break; }
                std::string key = read_name();
                if (key.empty()) fail("bad attribute in <" + element->name + ">");
                skip_space();
                if (i_ >= s_.size() || s_[i_] != '=') fail("attribute without value in <" + element->name + ">");
                ++i_;
                skip_space();
                if (i_ >= s_.size() || (s_[i_] != '"' && s_[i_] != '\'')) fail("unquoted attribute in <" + element->name + ">");
                const char quote = s_[i_++];
                const auto end = s_.find(quote, i_);
                if (end == std::string_view::npos) fail("unterminated attribute in <" + element->name + ">");
                element->attributes.emplace_back(std::move(key), decode_entities(s_.substr(i_, end - i_)));
                i_ = end + 1;
            }
            XmlElement* raw = element.get();
            if (current) {
                element->parent = current;
                current->children.push_back(std::move(element));
            } else if (!root) {
                root = std::move(element);
            } else {
                fail("more than one root element");
            }
            if (!self_closing) current = raw;
        }
        if (current) fail("unclosed element <" + current->name + ">");
        if (!root) fail("no root element");
        return root;
    }

private:
    [[noreturn]] void fail(const std::string& why) const {
        throw std::runtime_error("XML: " + why + " (offset " + std::to_string(i_) + ")");
    }
    bool starts_with(std::string_view p) const { return s_.substr(i_, p.size()) == p; }
    void skip_space() {
        while (i_ < s_.size() && is_space(s_[i_])) ++i_;
    }
    void skip_past(std::string_view marker) {
        const auto end = s_.find(marker, i_);
        if (end == std::string_view::npos) fail("unterminated markup");
        i_ = end + marker.size();
    }
    std::string read_name() {
        const auto start = i_;
        while (i_ < s_.size() && is_name_char(s_[i_])) ++i_;
        return std::string(s_.substr(start, i_ - start));
    }

    std::string_view s_;
    std::size_t i_ = 0;
};

} // namespace

std::unique_ptr<XmlElement> parse_xml(std::string_view text) { return Parser(text).run(); }

} // namespace xfade::setmap
