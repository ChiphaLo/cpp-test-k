// YAML loading and dumping through libyaml, mirroring serde_yaml 0.9.
//
// serde_yaml is built on unsafe-libyaml (a transpile of libyaml 0.2.5), so the
// C libyaml parser and emitter give the same events, error texts and output
// layout. This file reproduces serde_yaml's glue: scalar resolution, anchors,
// duplicate-key and recursion errors, and the scalar styles it asks for when
// serializing.
#include <yaml.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "koipy/json_writer.hpp"
#include "koipy/strutil.hpp"
#include "koipy/value.hpp"

namespace koipy {

namespace {

struct Mark {
    std::size_t index = 0;
    std::size_t line = 0;
    std::size_t column = 0;
};

std::string mark_text(const Mark& m) {
    if (m.line != 0 || m.column != 0) {
        return "line " + std::to_string(m.line + 1) + " column " + std::to_string(m.column + 1);
    }
    return "position " + std::to_string(m.index);
}

Mark from_sys(const yaml_mark_t& m) { return Mark{m.index, m.line, m.column}; }

// libyaml::Error Display.
YamlError parser_error(const yaml_parser_t& parser) {
    std::string problem = parser.problem ? parser.problem : "libyaml parser failed but there is no error";
    Mark pm = from_sys(parser.problem_mark);
    std::string text = problem;
    if (pm.line != 0 || pm.column != 0) {
        text += " at " + mark_text(pm);
    } else if (parser.problem_offset != 0) {
        text += " at position " + std::to_string(parser.problem_offset);
    }
    if (parser.context) {
        text += ", ";
        text += parser.context;
        Mark cm = from_sys(parser.context_mark);
        if ((cm.line != 0 || cm.column != 0) && (cm.line != pm.line || cm.column != pm.column)) {
            text += " at " + mark_text(cm);
        }
    }
    return YamlError(text, pm.line + 1, pm.column + 1);
}

enum class Kind { Scalar, SeqStart, SeqEnd, MapStart, MapEnd, Alias, Void };

struct Ev {
    Kind kind = Kind::Void;
    std::string value;   // scalar text
    std::string tag;     // empty when absent
    bool plain = false;  // scalar style is plain
    std::size_t alias = 0;
    std::size_t children = 0;  // direct child nodes of a SeqStart / MapStart
    Mark mark;
};

struct Document {
    std::vector<Ev> events;
    std::map<std::size_t, std::size_t> aliases;  // anchor id -> event index
    bool has_alias = false;  // some node is read twice, so event text must stay
    std::unique_ptr<YamlError> error;
};

class Parser {
public:
    explicit Parser(std::string_view text) : input_(text) {
        yaml_parser_initialize(&parser_);
        yaml_parser_set_input_string(&parser_, reinterpret_cast<const unsigned char*>(input_.data()), input_.size());
    }
    ~Parser() { yaml_parser_delete(&parser_); }
    Parser(const Parser&) = delete;
    Parser& operator=(const Parser&) = delete;

    // Returns false when the stream has ended. Mirrors serde_yaml's Loader.
    bool next_document(Document& doc) {
        if (done_) return false;
        bool first = document_count_ == 0;
        ++document_count_;
        std::map<std::string, std::size_t> anchors;
        // Open collections, as event indexes, to count their children.
        std::vector<std::size_t> open;
        auto opens_node = [&]() {
            if (!open.empty()) ++doc.events[open.back()].children;
        };
        while (true) {
            yaml_event_t event;
            if (parser_.error != YAML_NO_ERROR || !yaml_parser_parse(&parser_, &event)) {
                doc.error = std::make_unique<YamlError>(parser_error(parser_));
                done_ = true;
                return true;
            }
            Mark mark = from_sys(event.start_mark);
            Ev ev;
            ev.mark = mark;
            bool push = true;
            auto take_anchor = [&](const yaml_char_t* anchor) {
                if (!anchor) return;
                std::size_t id = anchors.size();
                anchors[reinterpret_cast<const char*>(anchor)] = id;
                doc.aliases[id] = doc.events.size();
            };
            switch (event.type) {
                case YAML_STREAM_START_EVENT:
                case YAML_DOCUMENT_START_EVENT:
                    push = false;
                    break;
                case YAML_STREAM_END_EVENT:
                    yaml_event_delete(&event);
                    done_ = true;
                    if (first) {
                        if (doc.events.empty()) {
                            Ev v;
                            v.kind = Kind::Void;
                            v.mark = mark;
                            doc.events.push_back(v);
                        }
                        return true;
                    }
                    return false;
                case YAML_DOCUMENT_END_EVENT:
                    yaml_event_delete(&event);
                    return true;
                case YAML_ALIAS_EVENT: {
                    std::string name(reinterpret_cast<const char*>(event.data.alias.anchor));
                    auto it = anchors.find(name);
                    if (it == anchors.end()) {
                        yaml_event_delete(&event);
                        std::string text = "unknown anchor";
                        if (mark.line != 0 || mark.column != 0) text += " at " + mark_text(mark);
                        doc.error = std::make_unique<YamlError>(text, mark.line + 1, mark.column + 1);
                        return true;
                    }
                    ev.kind = Kind::Alias;
                    ev.alias = it->second;
                    doc.has_alias = true;
                    opens_node();
                    break;
                }
                case YAML_SCALAR_EVENT:
                    take_anchor(event.data.scalar.anchor);
                    ev.kind = Kind::Scalar;
                    ev.value.assign(reinterpret_cast<const char*>(event.data.scalar.value), event.data.scalar.length);
                    if (event.data.scalar.tag) ev.tag = reinterpret_cast<const char*>(event.data.scalar.tag);
                    ev.plain = event.data.scalar.style == YAML_PLAIN_SCALAR_STYLE;
                    opens_node();
                    break;
                case YAML_SEQUENCE_START_EVENT:
                    take_anchor(event.data.sequence_start.anchor);
                    ev.kind = Kind::SeqStart;
                    if (event.data.sequence_start.tag) {
                        ev.tag = reinterpret_cast<const char*>(event.data.sequence_start.tag);
                    }
                    opens_node();
                    open.push_back(doc.events.size());
                    break;
                case YAML_SEQUENCE_END_EVENT:
                    ev.kind = Kind::SeqEnd;
                    if (!open.empty()) open.pop_back();
                    break;
                case YAML_MAPPING_START_EVENT:
                    take_anchor(event.data.mapping_start.anchor);
                    ev.kind = Kind::MapStart;
                    if (event.data.mapping_start.tag) {
                        ev.tag = reinterpret_cast<const char*>(event.data.mapping_start.tag);
                    }
                    opens_node();
                    open.push_back(doc.events.size());
                    break;
                case YAML_MAPPING_END_EVENT:
                    ev.kind = Kind::MapEnd;
                    if (!open.empty()) open.pop_back();
                    break;
                default:
                    push = false;
                    break;
            }
            yaml_event_delete(&event);
            if (push) doc.events.push_back(std::move(ev));
        }
    }

private:
    std::string input_;
    yaml_parser_t parser_{};
    bool done_ = false;
    std::size_t document_count_ = 0;
};

// serde_yaml Path rendering.
struct PathSeg {
    enum Type { Root, Seq, Map, Alias, Unknown } type = Root;
    const PathSeg* parent = nullptr;
    std::size_t index = 0;
    std::string_view key;
};

std::string path_text(const PathSeg& p);

std::string parent_text(const PathSeg& p) {
    if (p.type == PathSeg::Root) return "";
    return path_text(p) + ".";
}

std::string path_text(const PathSeg& p) {
    switch (p.type) {
        case PathSeg::Root:
            return ".";
        case PathSeg::Seq:
            return path_text(*p.parent) + "[" + std::to_string(p.index) + "]";
        case PathSeg::Map:
            return parent_text(*p.parent) + std::string(p.key);
        case PathSeg::Alias:
            return path_text(*p.parent);
        case PathSeg::Unknown:
            return parent_text(*p.parent) + "?";
    }
    return ".";
}

// A deserialize error that still needs serde_yaml's fix_mark treatment.
struct PendingError {
    std::string message;
    bool has_pos = false;
};

YamlError located(const std::string& message, const Mark& mark, const PathSeg& path) {
    std::string text;
    std::string p = path_text(path);
    if (p != ".") text += p + ": ";
    text += message;
    if (mark.line != 0 || mark.column != 0) text += " at " + mark_text(mark);
    return YamlError(text, mark.line + 1, mark.column + 1);
}

bool is_std_tag(const std::string& tag, const char* name) {
    return tag == std::string("tag:yaml.org,2002:") + name || tag == std::string("!!") + name;
}

std::string duplicate_message(const Value& key) {
    std::string out = "duplicate entry ";
    if (key.is_null()) return out + "with null key";
    if (key.is_boolean()) return out + "with key `" + (key.get<bool>() ? "true" : "false") + "`";
    if (key.is_number()) return out + "with key " + number_to_string(key);
    if (key.is_string()) return out + "with key " + rust_debug_str(key.get<std::string>());
    return out + "in YAML map";
}

// Positions of a map's keys, hashed, so that duplicate checks stay O(1) in
// large maps. Slots hold key indexes into the map, plus one for the probe.
class KeyIndex {
public:
    explicit KeyIndex(const Value::object_t& obj) : obj_(obj) {}

    using Entries = std::vector<Value::object_t::value_type>;

    // True when `key` is already in the map; otherwise remembers that it
    // will be at index obj.size() once appended.
    bool seen_or_add(const std::string& key) {
        if (obj_.size() < kLinearLimit) {
            for (const auto& entry : obj_)
                if (entry.first == key) return true;
            return false;
        }
        if (slots_.empty()) rebuild(obj_.size() * 4);
        if ((obj_.size() + 1) * 2 > slots_.size()) rebuild(slots_.size() * 2);
        std::size_t mask = slots_.size() - 1;
        for (std::size_t i = hash(key) & mask;; i = (i + 1) & mask) {
            std::uint32_t slot = slots_[i];
            if (slot == 0) {
                slots_[i] = std::uint32_t(obj_.size() + 1);
                return false;
            }
            if (entries()[slot - 1].first == key) return true;
        }
    }

private:
    static constexpr std::size_t kLinearLimit = 12;

    // ordered_map is a vector of pairs; index it as one.
    const Entries& entries() const { return obj_; }

    static std::size_t hash(const std::string& key) { return std::hash<std::string_view>{}(key); }

    void rebuild(std::size_t size) {
        std::size_t n = 16;
        while (n < size) n *= 2;
        slots_.assign(n, 0);
        std::size_t mask = n - 1;
        for (std::size_t k = 0; k < obj_.size(); ++k) {
            std::size_t i = hash(entries()[k].first) & mask;
            while (slots_[i] != 0) i = (i + 1) & mask;
            slots_[i] = std::uint32_t(k + 1);
        }
    }

    const Value::object_t& obj_;
    std::vector<std::uint32_t> slots_;
};

class Builder {
public:
    // When no alias reads a node twice, scalar text is moved out of the
    // events instead of copied.
    explicit Builder(Document& doc) : doc_(doc), take_text_(!doc.has_alias) {}

    Value build() {
        PathSeg root;
        std::size_t pos = 0;
        return value_at(pos, root, 128);
    }

private:
    Value scalar_value(Ev& ev, bool take) {
        const std::string& tag = ev.tag;
        auto text = [&]() -> Value { return take ? Value(std::move(ev.value)) : Value(ev.value); };
        auto plain = [&]() -> Value {
            return take ? yaml_resolve_plain_scalar(std::move(ev.value)) : yaml_resolve_plain_scalar(ev.value);
        };
        if (!tag.empty()) {
            if (is_std_tag(tag, "str")) return text();
            if (is_std_tag(tag, "bool") || is_std_tag(tag, "int") || is_std_tag(tag, "float") ||
                is_std_tag(tag, "null")) {
                return plain();
            }
            // Custom tags become serde_yaml::Value::Tagged upstream; the C++
            // Value has no tag slot, so the payload is kept as if untagged.
            if (ev.plain) return plain();
            return text();
        }
        if (ev.plain) return plain();
        return text();
    }

    Value value_at(std::size_t& pos, const PathSeg& path, int depth) {
        Ev& ev = doc_.events.at(pos++);
        switch (ev.kind) {
            case Kind::Void:
                return Value(nullptr);
            case Kind::Alias: {
                std::size_t target = doc_.aliases.at(ev.alias);
                PathSeg alias_path;
                alias_path.type = PathSeg::Alias;
                alias_path.parent = &path;
                return value_at(target, alias_path, depth);
            }
            case Kind::Scalar:
                return scalar_value(ev, take_text_);
            case Kind::SeqStart: {
                if (depth <= 0) throw located("recursion limit exceeded", ev.mark, path);
                Value out = Value::array();
                auto& arr = out.get_ref<Value::array_t&>();
                arr.reserve(ev.children);
                std::size_t index = 0;
                while (doc_.events.at(pos).kind != Kind::SeqEnd) {
                    PathSeg item;
                    item.type = PathSeg::Seq;
                    item.parent = &path;
                    item.index = index++;
                    arr.push_back(value_at(pos, item, depth - 1));
                }
                ++pos;
                return out;
            }
            case Kind::MapStart: {
                if (depth <= 0) throw located("recursion limit exceeded", ev.mark, path);
                Value out = Value::object();
                auto& obj = out.get_ref<Value::object_t&>();
                obj.reserve(ev.children / 2);
                KeyIndex keys(obj);
                while (doc_.events.at(pos).kind != Kind::MapEnd) {
                    Ev& key_ev = doc_.events.at(pos);
                    Value key;
                    if (key_ev.kind == Kind::Scalar) {
                        // The key text stays in the event for the value's path.
                        ++pos;
                        key = scalar_value(key_ev, false);
                    } else {
                        PathSeg key_path;
                        key_path.type = PathSeg::Unknown;
                        key_path.parent = &path;
                        key = value_at(pos, key_path, depth - 1);
                    }
                    std::string key_str;
                    if (key.is_string()) {
                        key_str = std::move(key.get_ref<std::string&>());
                    } else if (key.is_null()) {
                        key_str = "null";
                    } else if (key.is_boolean()) {
                        key_str = key.get<bool>() ? "true" : "false";
                    } else if (key.is_number()) {
                        key_str = number_to_string(key);
                    } else {
                        key_str = to_json_string(key, false);
                    }
                    if (keys.seen_or_add(key_str)) {
                        if (key.is_string()) key = Value(key_str);
                        throw located(duplicate_message(key), ev.mark, path);
                    }
                    PathSeg value_path;
                    if (key_ev.kind == Kind::Scalar) {
                        value_path.type = PathSeg::Map;
                        value_path.key = key_ev.value;
                    } else {
                        value_path.type = PathSeg::Unknown;
                    }
                    value_path.parent = &path;
                    Value item = value_at(pos, value_path, depth - 1);
                    obj.emplace_back(std::move(key_str), std::move(item));
                }
                ++pos;
                return out;
            }
            case Kind::SeqEnd:
            case Kind::MapEnd:
                break;
        }
        throw YamlError("unexpected end of collection", std::nullopt, std::nullopt);
    }

    Document& doc_;
    bool take_text_;
};

// ---- emitter ------------------------------------------------------------

class Emitter {
public:
    Emitter() {
        yaml_emitter_initialize(&emitter_);
        yaml_emitter_set_unicode(&emitter_, 1);
        yaml_emitter_set_width(&emitter_, -1);
        yaml_emitter_set_output(&emitter_, &Emitter::write_handler, this);
    }
    ~Emitter() { yaml_emitter_delete(&emitter_); }
    Emitter(const Emitter&) = delete;
    Emitter& operator=(const Emitter&) = delete;

    std::string dump(const Value& value) {
        collect_used(value);
        yaml_event_t ev;
        yaml_stream_start_event_initialize(&ev, YAML_UTF8_ENCODING);
        emit(ev);
        yaml_document_start_event_initialize(&ev, nullptr, nullptr, nullptr, 1);
        emit(ev);
        node(value);
        yaml_document_end_event_initialize(&ev, 1);
        emit(ev);
        yaml_stream_end_event_initialize(&ev);
        emit(ev);
        yaml_emitter_flush(&emitter_);
        std::string out = restore_astral(out_);
        // C libyaml 0.2.5 closes a stream whose last scalar is a keep-chomped
        // block ("|+") with an explicit "..." line; the libyaml that serde_yaml
        // links does not, so drop it.
        if (out.size() >= 4 && out.compare(out.size() - 4, 4, "...\n") == 0 &&
            (out.size() == 4 || out[out.size() - 5] == '\n')) {
            out.resize(out.size() - 4);
        }
        return out;
    }

private:
    static int write_handler(void* data, unsigned char* buffer, size_t size) {
        static_cast<Emitter*>(data)->out_.append(reinterpret_cast<const char*>(buffer), size);
        return 1;
    }

    void emit(yaml_event_t& ev) {
        if (!yaml_emitter_emit(&emitter_, &ev)) {
            std::string problem = emitter_.problem ? emitter_.problem : "libyaml emitter failed but there is no error";
            throw YamlError(problem, std::nullopt, std::nullopt);
        }
    }

    // C libyaml 0.2.5 counts characters outside the BMP as non-printable and
    // escapes them ("\U0001F600"); the libyaml in serde_yaml prints them as
    // they are. Each such character is swapped for an unused private-use BMP
    // character while emitting and swapped back in the output.
    void collect_used(const Value& value) {
        if (value.is_string()) {
            mark_used(value.get_ref<const std::string&>());
        } else if (value.is_object()) {
            for (auto it = value.begin(); it != value.end(); ++it) {
                mark_used(it.key());
                collect_used(it.value());
            }
        } else if (value.is_array()) {
            for (const auto& item : value) collect_used(item);
        }
    }

    void mark_used(const std::string& text) {
        for (char32_t cp : utf8_decode(text)) {
            if (cp >= 0xE000 && cp <= 0xF8FF) used_.insert(cp);
        }
    }

    std::string mask_astral(const std::string& text) {
        bool astral = std::any_of(text.begin(), text.end(),
                                  [](char ch) { return (static_cast<unsigned char>(ch) & 0xF8) == 0xF0; });
        if (!astral) return text;
        std::string out;
        for (char32_t cp : utf8_decode(text)) {
            if (cp > 0xFFFF) {
                auto found = to_placeholder_.find(cp);
                if (found == to_placeholder_.end()) {
                    while (used_.count(next_placeholder_)) ++next_placeholder_;
                    if (next_placeholder_ > 0xF8FF) throw YamlError("too many distinct astral characters", {}, {});
                    found = to_placeholder_.emplace(cp, next_placeholder_).first;
                    from_placeholder_.emplace(next_placeholder_, cp);
                    used_.insert(next_placeholder_);
                }
                cp = found->second;
            }
            utf8_append(out, cp);
        }
        return out;
    }

    std::string restore_astral(const std::string& text) const {
        if (from_placeholder_.empty()) return text;
        std::string out;
        for (char32_t cp : utf8_decode(text)) {
            auto found = from_placeholder_.find(cp);
            utf8_append(out, found == from_placeholder_.end() ? cp : found->second);
        }
        return out;
    }

    void scalar(const std::string& raw, yaml_scalar_style_t style) {
        const std::string text = mask_astral(raw);
        yaml_event_t ev;
        yaml_scalar_event_initialize(&ev, nullptr, nullptr,
                                     reinterpret_cast<yaml_char_t*>(const_cast<char*>(text.data())),
                                     static_cast<int>(text.size()), 1, 1, style);
        emit(ev);
    }

    // serde_yaml's serialize_str style inference.
    void string_scalar(const std::string& text) {
        yaml_scalar_style_t style = YAML_ANY_SCALAR_STYLE;
        if (text.find('\n') != std::string::npos) {
            style = YAML_LITERAL_SCALAR_STYLE;
        } else {
            Value resolved = yaml_resolve_plain_scalar(text);
            if (!resolved.is_string()) {
                style = YAML_SINGLE_QUOTED_SCALAR_STYLE;
            } else if (yaml_digits_but_not_number(text)) {
                style = YAML_SINGLE_QUOTED_SCALAR_STYLE;
            }
        }
        scalar(text, style);
    }

    void node(const Value& value) {
        yaml_event_t ev;
        switch (value.type()) {
            case Value::value_t::null:
            case Value::value_t::discarded:
                scalar("null", YAML_PLAIN_SCALAR_STYLE);
                return;
            case Value::value_t::boolean:
                scalar(value.get<bool>() ? "true" : "false", YAML_PLAIN_SCALAR_STYLE);
                return;
            case Value::value_t::number_integer:
            case Value::value_t::number_unsigned:
            case Value::value_t::number_float:
                scalar(number_to_string(value), YAML_PLAIN_SCALAR_STYLE);
                return;
            case Value::value_t::string:
                string_scalar(value.get_ref<const std::string&>());
                return;
            case Value::value_t::array:
                yaml_sequence_start_event_initialize(&ev, nullptr, nullptr, 1, YAML_ANY_SEQUENCE_STYLE);
                emit(ev);
                for (const auto& item : value) node(item);
                yaml_sequence_end_event_initialize(&ev);
                emit(ev);
                return;
            case Value::value_t::object:
                yaml_mapping_start_event_initialize(&ev, nullptr, nullptr, 1, YAML_ANY_MAPPING_STYLE);
                emit(ev);
                for (auto it = value.begin(); it != value.end(); ++it) {
                    string_scalar(it.key());
                    node(it.value());
                }
                yaml_mapping_end_event_initialize(&ev);
                emit(ev);
                return;
            case Value::value_t::binary:
                throw YamlError("serialization and deserialization of bytes in YAML is not implemented", std::nullopt,
                                std::nullopt);
        }
    }

    yaml_emitter_t emitter_{};
    std::string out_;
    std::set<char32_t> used_;
    std::map<char32_t, char32_t> to_placeholder_;
    std::map<char32_t, char32_t> from_placeholder_;
    char32_t next_placeholder_ = 0xE000;
};

}  // namespace

Value load_yaml(std::string_view text) {
    Parser parser(text);
    Document first;
    if (!parser.next_document(first)) return Value(nullptr);
    Value value;
    if (!first.events.empty()) {
        // Events gathered before an error are still deserialized first, like
        // serde_yaml; a truncated stream then surfaces the parser error.
        try {
            value = Builder(first).build();
        } catch (const std::out_of_range&) {
            if (first.error) throw *first.error;
            throw YamlError("EOF while parsing a value", std::nullopt, std::nullopt);
        }
    }
    if (first.error) throw *first.error;
    Document second;
    if (parser.next_document(second)) {
        throw YamlError("deserializing from YAML containing more than one document is not supported", std::nullopt,
                        std::nullopt);
    }
    return value;
}

std::string to_yaml_string(const Value& value) {
    Emitter emitter;
    return emitter.dump(value);
}

}  // namespace koipy
