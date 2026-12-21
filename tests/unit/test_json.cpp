#include "Test.h"
#include "core/Json.h"

using namespace lc;

TEST(json_parses_scalars_and_nesting) {
    auto v = json::Parse(R"({"a":1,"b":[true,false,null],"c":{"d":"x"},"e":-2.5e2})");
    REQUIRE(v.has_value());
    CHECK(v->isObject());
    CHECK_EQ(v->find("a")->asNumber(), 1.0);
    CHECK_EQ(v->find("b")->asArray().size(), size_t(3));
    CHECK(v->find("b")->asArray()[2].isNull());
    CHECK_EQ(v->find("c")->find("d")->asString(), std::string("x"));
    CHECK_EQ(v->find("e")->asNumber(), -250.0);
}

TEST(json_unicode_escapes_and_surrogates) {
    auto v = json::Parse(R"(["\u00e9", "\ud83c\udfae", "tab\tnl\n"])");
    REQUIRE(v.has_value());
    CHECK_EQ(v->asArray()[0].asString(), std::string("\xC3\xA9"));
    CHECK_EQ(v->asArray()[1].asString(), std::string("\xF0\x9F\x8E\xAE"));
    CHECK_EQ(v->asArray()[2].asString(), std::string("tab\tnl\n"));
}

TEST(json_rejects_malformed_input) {
    const char* bad[] = {"", "{", "{\"a\":}", "[1,]", "{\"a\" 1}", "tru", "\"unterminated", "[1 2]",
                         "{\"a\":1}}", "01", "\"\\ud800\"", "nan", "\"ctl\x01\""};
    for (const char* b : bad) {
        json::ParseError err;
        CHECK(!json::Parse(b, &err).has_value());
    }
}

TEST(json_skips_utf8_bom) {
    auto v = json::Parse("\xEF\xBB\xBF{\"k\":2}");
    REQUIRE(v.has_value());
    CHECK_EQ(v->find("k")->asNumber(), 2.0);
}

TEST(json_enforces_depth_and_size_limits) {
    std::string deep(100, '[');
    deep += std::string(100, ']');
    CHECK(!json::Parse(deep).has_value());
    json::ParseLimits small;
    small.maxBytes = 8;
    CHECK(!json::Parse("[1,2,3,4,5,6]", nullptr, small).has_value());
}

TEST(json_serialize_roundtrip_preserves_order_and_escapes) {
    json::Value v;
    v.set("z", 1);
    v.set("a", "quote\" back\\ ctl\x01");
    json::Value arr;
    arr.push(true);
    arr.push(nullptr);
    v.set("arr", arr);
    const std::string text = json::Serialize(v, false);
    CHECK(text.find("\"z\"") < text.find("\"a\""));
    auto back = json::Parse(text);
    REQUIRE(back.has_value());
    CHECK_EQ(back->find("a")->asString(), std::string("quote\" back\\ ctl\x01"));
    CHECK(back->find("arr")->asArray()[0].asBool());
}

TEST(json_set_replaces_existing_key) {
    json::Value v;
    v.set("k", 1);
    v.set("k", 2);
    CHECK_EQ(v.asObject().size(), size_t(1));
    CHECK_EQ(v.find("k")->asNumber(), 2.0);
}

TEST(json_accessors_have_safe_defaults) {
    json::Value v(3);
    CHECK_EQ(v.asString(), std::string());
    CHECK(v.asArray().empty());
    CHECK(v.find("x") == nullptr);
    CHECK_EQ(v.asBool(true), true);
}
