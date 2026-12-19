// Port of bot/src/query/{callback_uri,keyboard}.rs.
#include "koipy/bot/keyboard.hpp"

#include <algorithm>

#include "koipy/localization/pack.hpp"
#include "koipy/localization/parser.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {

std::string_view strip_scheme(std::string_view cb) {
    std::string prefix = std::string(KOIPY_SCHEME) + ":";
    if (cb.substr(0, prefix.size()) == prefix) return cb.substr(prefix.size());
    return cb;
}

std::pair<std::string, std::string> split_path_query(std::string_view rest) {
    std::string_view without_fragment = rest.substr(0, rest.find('#'));
    std::size_t q = without_fragment.find('?');
    if (q == std::string_view::npos) return {std::string(without_fragment), std::string()};
    return {std::string(without_fragment.substr(0, q)), std::string(without_fragment.substr(q + 1))};
}

std::string quote_plus(std::string_view s) {
    static constexpr char HEX[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (unsigned char b : s) {
        bool keep = (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') || b == '.' ||
                    b == '_' || b == '-' || b == '~';
        if (keep) {
            out.push_back(static_cast<char>(b));
        } else if (b == ' ') {
            out.push_back('+');
        } else {
            out.push_back('%');
            out.push_back(HEX[b >> 4]);
            out.push_back(HEX[b & 15]);
        }
    }
    return out;
}

std::string unquote_plus(std::string_view s) {
    auto hexval = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string decoded;
    decoded.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        char c = s[i];
        if (c == '+') {
            decoded.push_back(' ');
            ++i;
        } else if (c == '%') {
            // u8::from_str_radix accepts a leading '+' ("%+F" -> 0x0F).
            int value = -1;
            if (i + 3 <= s.size()) {
                char a = s[i + 1], b = s[i + 2];
                if (a == '+' && hexval(b) >= 0) value = hexval(b);
                else if (hexval(a) >= 0 && hexval(b) >= 0) value = hexval(a) * 16 + hexval(b);
            }
            if (value >= 0) {
                decoded.push_back(static_cast<char>(value));
                i += 3;
            } else {
                decoded.push_back('%');
                ++i;
            }
        } else {
            decoded.push_back(c);
            ++i;
        }
    }
    return utf8_lossy(decoded);
}

std::vector<std::pair<std::string, std::string>> parse_qs(std::string_view query, bool keep_blank_values) {
    std::vector<std::pair<std::string, std::string>> pairs;
    for (const std::string& field : split(query, "&")) {
        if (field.empty()) continue;
        std::string_view name, value;
        std::size_t eq = field.find('=');
        if (eq != std::string::npos) {
            name = std::string_view(field).substr(0, eq);
            value = std::string_view(field).substr(eq + 1);
        } else {
            if (!keep_blank_values) continue;
            name = field;
        }
        if (!keep_blank_values && value.empty()) continue;
        pairs.emplace_back(unquote_plus(name), unquote_plus(value));
    }
    return pairs;
}

std::string build_callback_uri(std::string_view path,
                               const std::vector<std::pair<std::string, std::optional<std::string>>>& params) {
    std::string out = std::string(KOIPY_SCHEME) + ":" + std::string(path);
    if (params.empty()) return out;
    std::vector<std::string> parts;
    for (const auto& [k, v] : params) {
        if (v) parts.push_back(quote_plus(k) + "=" + quote_plus(*v));
    }
    return out + "?" + join(parts, "&");
}

std::string build_from_api(std::string_view api_value, const std::vector<std::pair<std::string, std::string>>& params) {
    auto [path, query] = split_path_query(api_value);
    std::string base = std::string(KOIPY_SCHEME) + ":" + path;
    auto find_page = [&]() -> const std::string* {
        for (const auto& [k, v] : params)
            if (k == "page") return &v;
        return nullptr;
    };

    if (query.empty() && !api_value.empty() && api_value.back() == '/') {
        if (const std::string* v = find_page()) return base + *v;
        if (params.size() == 1) return base + params[0].second;
        return base;
    }

    std::vector<std::pair<std::string, std::string>> merged;
    for (auto& [k, v] : parse_qs(query, true)) {
        auto slot = std::find_if(merged.begin(), merged.end(), [&](const auto& e) { return e.first == k; });
        if (slot != merged.end()) slot->second = v;
        else merged.emplace_back(k, v);
    }
    if (merged.empty()) {
        if (const std::string* v = find_page()) return base + "?page=" + *v;
    }
    for (const auto& [k, v] : params) {
        auto slot = std::find_if(merged.begin(), merged.end(), [&](const auto& e) { return e.first == k; });
        if (slot != merged.end()) slot->second = v;
        else merged.emplace_back(k, v);
    }
    if (merged.empty()) return base;
    std::vector<std::string> parts;
    for (const auto& [k, v] : merged) parts.push_back(quote_plus(k) + "=" + quote_plus(v));
    return base + "?" + join(parts, "&");
}

ParsedCallback parse_callback(std::string_view cb) {
    ParsedCallback res;
    if (cb.empty()) return res;
    std::string prefix = std::string(KOIPY_SCHEME) + ":";
    if (cb.substr(0, prefix.size()) == prefix) {
        auto [path, query] = split_path_query(cb.substr(prefix.size()));
        res.path = path;
        for (auto& [k, v] : parse_qs(query, false)) res.params.emplace(k, v);  // first wins
        return res;
    }
    if (cb.front() == '/') {
        auto [path, query] = split_path_query(cb);
        res.path = path;
        for (auto& [k, v] : parse_qs(query, true)) {
            std::string value = v;
            if (std::size_t colon = value.find(':'); colon != std::string::npos) {
                res.params["action"] = value.substr(0, colon);
                value = value.substr(colon + 1);
            }
            res.params[k] = value;
        }
        return res;
    }
    if (std::size_t colon = cb.find(':'); colon != std::string_view::npos) {
        res.params["action"] = std::string(cb.substr(0, colon));
        res.params["value"] = std::string(cb.substr(colon + 1));
        return res;
    }
    res.params["raw"] = std::string(cb);
    return res;
}

// --- keyboard.rs ---

InlineButton InlineButton::localized(std::string_view text, std::string callback_data) {
    return {localization::loc_button(text, {}).first, std::move(callback_data), std::nullopt};
}

InlineButton InlineButton::url_button(std::string_view text, std::string url) {
    return {localization::loc_button(text, {}).first, std::string(), std::move(url)};
}

InlineButton InlineButton::blank() { return {std::string(BLANK_BTN), "blank", std::nullopt}; }

std::string build_callback_data(std::string_view contentprefix, std::string_view split, std::string_view call_ct) {
    if (!contentprefix.empty() && contentprefix.front() == '/') {
        auto [path, query] = split_path_query(contentprefix);
        auto qs = parse_qs(query, false);
        if (!qs.empty()) return build_from_api(contentprefix, {{qs.front().first, std::string(call_ct)}});
        if (contentprefix.back() == '/') return build_from_api(contentprefix, {{"value", std::string(call_ct)}});
    }
    return std::string(contentprefix) + std::string(split) + std::string(call_ct);
}

Keyboard build_content_keyboard(const std::vector<std::string>& content, std::string_view contentprefix,
                                std::string_view split, std::size_t start_idx, std::size_t end_idx,
                                std::size_t column, const std::vector<std::string>* call_content) {
    column = std::max<std::size_t>(column, 1);
    Keyboard keyboard;
    std::vector<InlineButton> temp_row;
    std::size_t end = std::min(end_idx, content.size());
    std::size_t begin = std::min(start_idx, end);
    for (std::size_t i = 0; begin + i < end; ++i) {
        const std::string& c = content[begin + i];
        if (i % column == 0 && i != 0) {
            keyboard.push_back(temp_row);
            temp_row.clear();
        }
        std::string_view call_ct = c;
        if (call_content && start_idx + i < call_content->size()) call_ct = (*call_content)[start_idx + i];
        std::string call_d = build_callback_data(contentprefix, split, call_ct);
        if (char_count(call_d) > CALLBACK_DATA_MAX_LENGTH) {
            log::error("按钮的回调数据过长，超过了：" + std::string(call_ct));
            continue;
        }
        temp_row.push_back(InlineButton::localized(c, std::move(call_d)));
    }
    keyboard.push_back(temp_row);
    return keyboard;
}

PageLang PageLang::from_pack(const localization::LanguagePack& pack) {
    auto get = [&](std::string_view key) { return pack.get_or(key, ""); };
    return {get("page"), get("page1"), get("page2"), get("page3"), get("page4"), get("page5"), get("page6")};
}

Keyboard page_frame(const PageLang& page_lang, std::string_view pageprefix, std::string_view contentprefix,
                    const std::vector<std::string>& content, std::string_view split, std::int64_t page,
                    std::size_t row, std::size_t column, const std::vector<std::string>* call_content) {
    std::size_t items_per_page = std::max<std::size_t>(row * column, 1);  // saturating on overflow is moot here
    auto max_page = static_cast<std::int64_t>(std::max<std::size_t>((content.size() + items_per_page - 1) / items_per_page, 1));
    page = std::clamp<std::int64_t>(page, 1, max_page);
    std::int64_t mp = max_page / 5 + 1;

    std::int64_t pre_page_num = std::max<std::int64_t>(page - 1, 1);
    std::int64_t next_page_num = std::min(page + 1, max_page);
    std::int64_t pre_page_num2 = std::max<std::int64_t>(page - mp, 1);
    std::int64_t next_page_num2 = std::min(page + mp, max_page);

    auto loc = [](std::string_view text) { return localization::loc_button(text, {}).first; };
    std::string page_unit = loc(page_lang.page);
    std::string label_pre2 = loc(page_lang.page6) + loc(page_lang.page4) + std::to_string(mp) + page_unit;
    std::string label_next2 = loc(page_lang.page3) + std::to_string(mp) + page_unit + loc(page_lang.page5);

    auto target = [&](std::int64_t n) {
        if (!pageprefix.empty() && pageprefix.front() == '/')
            return build_from_api(pageprefix, {{"page", std::to_string(n)}});
        return std::string(pageprefix) + std::to_string(n);
    };
    InlineButton pre_page = InlineButton::localized(page_lang.page1, target(pre_page_num));
    InlineButton next_page = InlineButton::localized(page_lang.page2, target(next_page_num));
    InlineButton pre_page2 = InlineButton::localized(label_pre2, target(pre_page_num2));
    InlineButton next_page2 = InlineButton::localized(label_next2, target(next_page_num2));

    InlineButton preview = InlineButton::localized(std::to_string(page) + "/" + std::to_string(max_page), "blank");
    InlineButton blankbtn = InlineButton::blank();
    if (page == 1) pre_page = blankbtn;
    if (page == max_page) next_page = blankbtn;

    auto start_idx = static_cast<std::size_t>(page - 1) * items_per_page;
    auto end_idx = static_cast<std::size_t>(page) * items_per_page;
    Keyboard keyboard = build_content_keyboard(content, contentprefix, split, start_idx, end_idx, column, call_content);
    keyboard.push_back({pre_page, preview, next_page});
    if (mp > 1) keyboard.push_back({pre_page2, blankbtn, next_page2});
    return keyboard;
}

namespace {

std::string stringify(const Value& value) {
    std::string raw;
    if (value.is_null()) return {};
    if (value.is_boolean()) raw = value.get<bool>() ? "true" : "false";
    else if (value.is_number()) raw = number_to_string(value);
    else if (value.is_string()) raw = value.get<std::string>();
    else {
        try {
            raw = std::string(trim_end(to_yaml_string(value)));
        } catch (...) {
            return {};
        }
    }
    return join(split_whitespace(raw), " ");
}

std::pair<std::string, const char*> first_match(const Value& map, std::initializer_list<const char*> keys,
                                                const char* skip) {
    for (const char* key : keys) {
        if (skip && std::string_view(key) == skip) continue;
        const Value* v = get(map, key);
        std::string value = v ? stringify(*v) : std::string();
        if (!value.empty() && value != "True" && value != "False" && value != "None") return {value, key};
    }
    return {std::string(), nullptr};
}

std::string describe(const Value& item) {
    if (!item.is_object()) return stringify(item);
    auto [primary, key] = first_match(item, {"name", "title", "comment", "id"}, nullptr);
    if (!primary.empty()) {
        if (char_count(primary) < ConfigButtonLabel::SHORT_PRIMARY) {
            auto [qualifier, unused] = first_match(item, {"id", "address"}, key);
            (void)unused;
            if (!qualifier.empty()) return primary + " · " + qualifier;
        }
        return primary;
    }
    return first_match(item, {"id", "address"}, nullptr).first;
}

}  // namespace

std::string ConfigButtonLabel::render(std::size_t index, const Value& item) {
    std::string label = describe(item);
    if (label.empty()) return "#" + std::to_string(index);
    std::u32string cps = utf8_decode(label);
    if (cps.size() <= MAX_LENGTH) return label;
    std::size_t head = (MAX_LENGTH - 1) / 2;
    std::size_t tail = MAX_LENGTH - 1 - head;
    return utf8_encode(cps.substr(0, head)) + "…" + utf8_encode(cps.substr(cps.size() - tail));
}

}  // namespace koipy::bot
