// Port of utils/src/parser/yaml_path.rs.
#include "koipy/parser/yaml_path.hpp"

#include "koipy/strutil.hpp"

namespace koipy::parser {

namespace {

[[noreturn]] void fail(PathError::Kind kind, const std::string& msg) { throw PathError(kind, msg); }

std::size_t ident_len(std::string_view s) {
    auto is_start = [](char b) { return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || b == '_'; };
    auto is_cont = [&](char b) { return is_start(b) || (b >= '0' && b <= '9') || b == '-'; };
    if (s.empty() || !is_start(s[0])) return 0;
    std::size_t len = 1;
    while (len < s.size() && is_cont(s[len])) ++len;
    return len;
}

Value* map_get(Value& v, const std::string& key) {
    if (!v.is_object()) return nullptr;
    auto it = v.find(key);
    return it == v.end() ? nullptr : &*it;
}

const Value& descend(const Value& value, const PathComponent& comp, std::size_t idx) {
    using K = PathError::Kind;
    if (comp.is_array_access) {
        const Value* cur = &value;
        if (comp.key) {
            if (!cur->is_object()) fail(K::InvalidDataType, "Expected dictionary at " + *comp.key);
            const Value* next = get(*cur, *comp.key);
            if (!next) fail(K::NotFound, "Invalid path at component " + std::to_string(idx));
            cur = next;
        }
        std::size_t i = comp.index.value_or(0);
        if (!cur->is_array()) fail(K::InvalidDataType, "Expected list at index " + std::to_string(i));
        if (i >= cur->size()) fail(K::NotFound, "List index out of range: " + std::to_string(i));
        return (*cur)[i];
    }
    std::string key = comp.key.value_or("");
    if (!value.is_object()) fail(K::InvalidDataType, "Expected dictionary at " + key);
    const Value* next = get(value, key);
    if (!next) fail(K::NotFound, "Key not found: " + key);
    return *next;
}

Value& descend_mut(Value& value, const PathComponent& comp, std::size_t idx) {
    return const_cast<Value&>(descend(value, comp, idx));
}

Value& resolve_last_mut(Value& current, const PathComponent& comp) {
    using K = PathError::Kind;
    if (!comp.key) return current;
    if (!current.is_object()) fail(K::InvalidDataType, "Expected dictionary at " + *comp.key);
    Value* v = map_get(current, *comp.key);
    if (!v) fail(K::NotFound, "Key not found: " + *comp.key);
    return *v;
}

void walk(const Value& data, const std::string& current_path, std::vector<std::string>& out) {
    if (data.is_object()) {
        for (auto it = data.begin(); it != data.end(); ++it) {
            std::string new_path = current_path == "$" ? "$." + it.key() : current_path + "." + it.key();
            out.push_back(new_path);
            walk(it.value(), new_path, out);
        }
    } else if (data.is_array()) {
        for (std::size_t i = 0; i < data.size(); ++i) {
            std::string new_path = current_path + "[" + std::to_string(i) + "]";
            out.push_back(new_path);
            walk(data[i], new_path, out);
        }
    }
}

}  // namespace

std::string PathError::kind_name() const {
    switch (kind_) {
        case Kind::Syntax: return "path_syntax";
        case Kind::NotFound: return "path_not_found";
        case Kind::InvalidDataType: return "invalid_data_type";
        case Kind::Validation: return "validation";
    }
    return "validation";
}

std::string PathComponent::to_string() const {
    if (key && index && is_array_access) return *key + "[" + std::to_string(*index) + "]";
    if (key) return *key;
    if (index) return "[" + std::to_string(*index) + "]";
    return "";
}

std::vector<PathComponent> validate_path(std::string_view path) {
    using K = PathError::Kind;
    if (path.empty()) fail(K::Syntax, "Path must be a non-empty string");
    if (path[0] != '$') fail(K::Syntax, "Path must start with $");
    std::string_view rest = path.substr(1);
    std::string invalid = "Invalid path syntax: " + std::string(path);
    if (rest.empty()) fail(K::Syntax, invalid);
    std::vector<PathComponent> components;
    while (!rest.empty()) {
        if (rest[0] != '.') fail(K::Syntax, invalid);
        std::string_view after_dot = rest.substr(1);
        std::size_t key_len = ident_len(after_dot);
        if (key_len == 0) fail(K::Syntax, invalid);
        std::string key(after_dot.substr(0, key_len));
        std::string_view cursor = after_dot.substr(key_len);
        PathComponent comp;
        comp.key = key;
        if (!cursor.empty() && cursor[0] == '[') {
            std::string_view bracket_rest = cursor.substr(1);
            std::string bad = "Invalid array index in path component: " + key + std::string(cursor);
            auto close = bracket_rest.find(']');
            if (close == std::string_view::npos) fail(K::Syntax, bad);
            auto parsed = parse_u64(bracket_rest.substr(0, close));
            if (!parsed) fail(K::Syntax, bad);
            comp.index = static_cast<std::size_t>(*parsed);
            comp.is_array_access = true;
            cursor = bracket_rest.substr(close + 1);
        }
        components.push_back(comp);
        rest = cursor;
    }
    return components;
}

YamlPathHandler YamlPathHandler::from_value(Value data) {
    if (!data.is_object() && !data.is_array()) {
        fail(PathError::Kind::Validation, "Root YAML content must be a dictionary or list");
    }
    return YamlPathHandler(std::move(data));
}

YamlPathHandler YamlPathHandler::from_yaml(std::string_view content) {
    Value data;
    try {
        data = load_yaml(content);
    } catch (const std::exception& e) {
        fail(PathError::Kind::Validation, std::string("Invalid YAML content: ") + e.what());
    }
    return from_value(std::move(data));
}

const Value& YamlPathHandler::get_value(std::string_view path) const {
    using K = PathError::Kind;
    if (path == ROOT_PATH) return data_;
    auto components = validate_path(path);
    const Value* current = &data_;
    for (std::size_t i = 0; i + 1 < components.size(); ++i) current = &descend(*current, components[i], i);
    const PathComponent& last = components.back();
    if (last.is_array_access) {
        const Value* target = current;
        if (last.key) {
            if (!current->is_object()) fail(K::InvalidDataType, "Expected dictionary at " + *last.key);
            target = get(*current, *last.key);
            if (!target) fail(K::NotFound, "Key not found: " + *last.key);
        }
        std::size_t idx = last.index.value_or(0);
        if (!target->is_array()) fail(K::InvalidDataType, "Expected list at final index " + std::to_string(idx));
        if (idx >= target->size()) fail(K::NotFound, "List index out of range: " + std::to_string(idx));
        return (*target)[idx];
    }
    std::string key = last.key.value_or("");
    if (!current->is_object()) fail(K::InvalidDataType, "Expected dictionary at " + key);
    const Value* v = get(*current, key);
    if (!v) fail(K::NotFound, "Key not found: " + key);
    return *v;
}

void YamlPathHandler::set_value(std::string_view path, Value value) {
    using K = PathError::Kind;
    auto components = validate_path(path);
    Value* current = &data_;
    for (std::size_t i = 0; i + 1 < components.size(); ++i) current = &descend_mut(*current, components[i], i);
    const PathComponent& last = components.back();
    if (last.is_array_access) {
        Value& target = resolve_last_mut(*current, last);
        std::size_t idx = last.index.value_or(0);
        if (!target.is_array()) fail(K::InvalidDataType, "Expected list at final index " + std::to_string(idx));
        if (idx >= target.size()) fail(K::NotFound, "List index out of range: " + std::to_string(idx));
        target[idx] = std::move(value);
    } else {
        std::string key = last.key.value_or("");
        if (!current->is_object()) fail(K::InvalidDataType, "Expected dictionary at " + key);
        (*current)[key] = std::move(value);
    }
}

void YamlPathHandler::del_value(std::string_view path) {
    using K = PathError::Kind;
    auto components = validate_path(path);
    Value* current = &data_;
    for (std::size_t i = 0; i + 1 < components.size(); ++i) current = &descend_mut(*current, components[i], i);
    const PathComponent& last = components.back();
    if (last.is_array_access) {
        Value& target = resolve_last_mut(*current, last);
        std::size_t idx = last.index.value_or(0);
        if (!target.is_array()) fail(K::InvalidDataType, "Expected list at final index " + std::to_string(idx));
        if (idx >= target.size()) fail(K::NotFound, "List index out of range: " + std::to_string(idx));
        target.erase(idx);
    } else {
        std::string key = last.key.value_or("");
        if (!current->is_object()) fail(K::InvalidDataType, "Expected dictionary at " + key);
        // serde_yaml Mapping::remove is a swap_remove.
        if (!swap_remove_key(*current, key)) fail(K::NotFound, "Key not found: " + key);
    }
}

std::vector<std::string> YamlPathHandler::get_all_paths(const std::string& prefix) const {
    std::vector<std::string> paths;
    walk(data_, prefix, paths);
    return paths;
}

}  // namespace koipy::parser
