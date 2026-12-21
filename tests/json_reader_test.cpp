// parse_json must give exactly what nlohmann's DOM parser gives.
#include <gtest/gtest.h>

#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "koipy/json_reader.hpp"

namespace {

using koipy::Value;

// Strict sameness: types (unsigned vs signed vs float), bit-exact doubles,
// and object key order.
bool same(const Value& a, const Value& b) {
    if (a.type() != b.type()) return false;
    switch (a.type()) {
        case Value::value_t::number_float: {
            double x = a.get<double>(), y = b.get<double>();
            return std::memcmp(&x, &y, sizeof x) == 0;
        }
        case Value::value_t::array:
            if (a.size() != b.size()) return false;
            for (std::size_t i = 0; i < a.size(); ++i)
                if (!same(a[i], b[i])) return false;
            return true;
        case Value::value_t::object: {
            if (a.size() != b.size()) return false;
            auto ia = a.begin();
            auto ib = b.begin();
            for (; ia != a.end(); ++ia, ++ib)
                if (ia.key() != ib.key() || !same(ia.value(), ib.value())) return false;
            return true;
        }
        default:
            return a == b;
    }
}

void expect_like_nlohmann(const std::string& text) {
    Value ref = Value::parse(text, nullptr, /*allow_exceptions=*/false);
    auto got = koipy::parse_json(text);
    if (ref.is_discarded()) {
        EXPECT_FALSE(got.has_value()) << "accepted: " << text;
    } else {
        ASSERT_TRUE(got.has_value()) << "rejected: " << text;
        EXPECT_TRUE(same(ref, *got)) << "differs: " << text << " -> " << got->dump() << " vs " << ref.dump();
    }
}

TEST(JsonReader, MatchesNlohmannOnEdgeCases) {
    const std::vector<std::string> cases = {
        "", " ", "null", "true", "false", "nul", "truex", "True", "NULL",
        "0", "-0", "00", "01", "-01", "1", "-1", "18446744073709551615", "18446744073709551616",
        "-9223372036854775808", "-9223372036854775809", "9223372036854775807", "9223372036854775808",
        "1.5", "-1.5", "1.", ".5", "1e5", "1E+5", "1e-5", "1e", "1e+", "-", "+1", "1.0e400", "-1e400",
        "1e-400", "4.9e-324", "2.2250738585072014e-308", "1.7976931348623157e308", "0.1", "123456789012345678901234567890",
        "-123456789012345678901234567890.5", "0x10", "Infinity", "NaN", "1 2", "1,", " \t\r\n1\n ",
        "\f1", "\v1", "1\f",
        "\"\"", "\"a\"", "\"a", "a\"", "\"\\\"\"", "\"\\\\\"", "\"\\/\"", "\"\\b\\f\\n\\r\\t\"", "\"\\x\"",
        "\"\\u0041\"", "\"\\u00e9\"", "\"\\u4e2d\"", "\"\\uD83D\\uDE00\"", "\"\\uD83D\"", "\"\\uDE00\"",
        "\"\\uD83Dx\"", "\"\\uD83D\\u0041\"", "\"\\u12\"", "\"\\uZZZZ\"", "\"\\u0000\"",
        std::string("\"a\0b\"", 5), "\"\x01\"", "\"\x1f\"", "\"\x7f\"", "\"\t\"",
        "\"中文\"", "\"\xc3\xa9\"", "\"\xc3\"", "\"\xc0\x80\"", "\"\xe0\x80\x80\"", "\"\xed\xa0\x80\"",
        "\"\xf0\x9f\x98\x80\"", "\"\xf4\x90\x80\x80\"", "\"\xff\"", "\"\x80\"",
        "[]", "[ ]", "[1]", "[1,]", "[,1]", "[1 2]", "[1,2", "[[[]]]", "[null, \"s\"]", "[1, [2, [3, {\"a\": []}]]]",
        "{}", "{ }", "{\"a\":1}", "{\"a\" : 1 , \"b\" : [true]}", "{\"a\":1,}", "{a:1}", "{\"a\"}", "{\"a\":}",
        "{\"a\":1 \"b\":2}", "{\"b\":1,\"a\":2}", "{\"a\":1,\"b\":2,\"a\":3}", "{\"\":0}",
        "{\"x\": 1.5, \"y\": [null, \"s\"]}", "{\"k\\u00e9\":\"v\"}", "{1:2}", "[}", "{]", "]", "}",
        "\"\\u0000x\"", "[\"\\ud800\\udc00\"]", "[-]", "[-a]", "[1.e1]", "[1e1.5]", "[01.5]", "[2.]",
    };
    for (const auto& c : cases) expect_like_nlohmann(c);
}

TEST(JsonReader, MatchesNlohmannOnDeepNesting) {
    for (int depth : {1, 100, 511, 512, 513, 2000}) {
        expect_like_nlohmann(std::string(depth, '[') + std::string(depth, ']'));
        expect_like_nlohmann(std::string(depth, '[') + std::string(depth - 1, ']'));
        std::string obj;
        for (int i = 0; i < depth; ++i) obj += "{\"a\":";
        obj += "1";
        obj += std::string(depth, '}');
        expect_like_nlohmann(obj);
    }
}

// Random documents built from JSON-ish pieces, then randomly damaged.
TEST(JsonReader, MatchesNlohmannOnRandomInput) {
    std::mt19937 rng(20261221);
    const std::vector<std::string> atoms = {
        "0", "-0", "7", "-12", "3.25", "-1e3", "1E-2", "18446744073709551615", "18446744073709551616",
        "-9223372036854775809", "1e999", "true", "false", "null", "\"\"", "\"s\"", "\"\\u4e2d\"",
        "\"\\uD83D\\uDE00\"", "\"\\n\"", "\"中\"", "01", "1.", "tru", "\"\\ud800\""};
    const std::string noise = " \t\r\n{}[],:\"\\-+.eE0123456789abfnrtu\x01\x7f\xc3\xa9\xff";
    std::function<std::string(int)> gen = [&](int depth) -> std::string {
        int pick = int(rng() % (depth > 4 ? 1 : 4));
        if (pick == 0) return atoms[rng() % atoms.size()];
        if (pick == 1 || pick == 2) {
            std::string s = "[";
            int n = int(rng() % 4);
            for (int i = 0; i < n; ++i) s += (i ? "," : "") + std::string(rng() % 2 ? " " : "") + gen(depth + 1);
            return s + "]";
        }
        std::string s = "{";
        int n = int(rng() % 4);
        for (int i = 0; i < n; ++i)
            s += (i ? "," : "") + std::string("\"k") + char('a' + rng() % 3) + "\":" + gen(depth + 1);
        return s + "}";
    };
    for (int round = 0; round < 20000; ++round) {
        std::string doc = gen(0);
        int damage = int(rng() % 3);
        for (int d = 0; d < damage && !doc.empty(); ++d) {
            std::size_t pos = rng() % doc.size();
            switch (rng() % 3) {
                case 0: doc.erase(pos, 1); break;
                case 1: doc.insert(pos, 1, noise[rng() % noise.size()]); break;
                default: doc[pos] = noise[rng() % noise.size()]; break;
            }
        }
        expect_like_nlohmann(doc);
        if (HasFailure()) return;
    }
}

}  // namespace
