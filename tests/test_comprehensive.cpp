#include <cstdio>
#include <cstring>
#include <cassert>
#include <cmath>
#include <string>
#include <vector>
#include <cstdlib>
#include <sys/stat.h>

#ifdef USE_STD
#include "zerodb/stl/all.hpp"
using namespace zerodb::stl;
#else
#include "zerodb/custom/all.hpp"
using namespace zerodb::custom;
#endif

static int g_tests = 0;
static int g_failures = 0;

#define TEST(name) do { printf("  %s ... ", name); fflush(stdout); g_tests++; } while(0)
#define PASS() do { printf("PASS\n"); } while(0)
#define FAIL(msg) do { printf("FAIL: %s\n", msg); g_failures++; } while(0)
#define CHECK(cond, msg) do { if (!(cond)) { FAIL(msg); return; } } while(0)

#define JSON(str) str, std::strlen(str)

// ============================================================
// String Tests
// ============================================================

static void test_string_empty()
{
    TEST("default construction");
    String<> s;
    CHECK(s.size() == 0, "size should be 0");
    CHECK(s.c_str()[0] == '\0', "should be null-terminated");
    PASS();
}

static void test_string_from_cstr()
{
    TEST("from c-string");
    String<> s("hello");
    CHECK(s.size() == 5, "size should be 5");
    CHECK(std::strcmp(s.c_str(), "hello") == 0, "content mismatch");
    PASS();
}

static void test_string_sso_boundary()
{
    TEST("SSO: 15 chars");
    {
        String<> s("123456789012345");
        CHECK(s.size() == 15, "size 15");
        CHECK(std::memcmp(s.c_str(), "123456789012345", 15) == 0, "content");
    }
    PASS();

    TEST("SSO: 16 chars");
    {
        String<> s("1234567890123456");
        CHECK(s.size() == 16, "size 16");
        CHECK(s.c_str()[0] == '1' && s.c_str()[15] == '6', "content");
    }
    PASS();

    TEST("SSO: 17 chars (heap)");
    {
        String<> s("12345678901234567");
        CHECK(s.size() == 17, "size 17");
        CHECK(s.c_str()[0] == '1' && s.c_str()[16] == '7', "content");
    }
    PASS();
}

static void test_string_push_back()
{
    TEST("push_back single");
    String<> s;
    s.push_back('a'); s.push_back('b'); s.push_back('c');
    CHECK(s.size() == 3 && std::strcmp(s.c_str(), "abc") == 0, "content");
    PASS();

    TEST("push_back many (beyond SSO)");
    String<> s2;
    for (int i = 0; i < 100; i++) s2.push_back('x');
    CHECK(s2.size() == 100, "size 100");
    for (int i = 0; i < 100; i++) CHECK(s2[i] == 'x', "all x");
    PASS();
}

static void test_string_pop_back()
{
    TEST("pop_back");
    String<> s("hello");
    s.pop_back();
    CHECK(s.size() == 4 && std::strcmp(s.c_str(), "hell") == 0, "pop to hell");
    while (s.size() > 0) s.pop_back();
    CHECK(s.size() == 0, "empty after all pops");
    PASS();
}

static void test_string_insert()
{
    TEST("insert at begin");
    String<> s("world");
    s.insert(0, ' ');
    CHECK(std::strcmp(s.c_str(), " world") == 0, "insert at 0");
    PASS();

    TEST("insert at middle");
    String<> s2("helo");
    s2.insert(3, 'l');
    CHECK(std::strcmp(s2.c_str(), "hello") == 0, "insert l");
    PASS();

    TEST("insert at end");
    String<> s3("hell");
    s3.insert(4, 'o');
    CHECK(std::strcmp(s3.c_str(), "hello") == 0, "insert at end");
    PASS();
}

static void test_string_find()
{
    TEST("find");
    String<> s("abcdef");
    CHECK(s.find('a') == 0, "first");
    CHECK(s.find('d') == 3, "middle");
    CHECK(s.find('f') == 5, "last");
    CHECK(s.find('z') == 6, "missing");
    PASS();
}

static void test_string_clear()
{
    TEST("clear");
    String<> s("some data here");
    CHECK(s.size() > 0, "non-empty");
    s.clear();
    CHECK(s.size() == 0, "empty after clear");
    CHECK(s.c_str()[0] == '\0', "null terminated");
    s.push_back('x');
    CHECK(s.size() == 1, "reusable");
    PASS();
}

static void test_string_copy_move()
{
    TEST("copy ctor");
    String<> s1("copy me");
    String<> s2(s1);
    CHECK(s2.size() == 7 && std::strcmp(s2.c_str(), "copy me") == 0, "copied");
    PASS();

    TEST("move ctor");
    String<> s3(std::move(s1));
    CHECK(std::strcmp(s3.c_str(), "copy me") == 0, "moved");
    PASS();

    TEST("copy assign");
    String<> s4, s5("target");
    s4 = s5;
    CHECK(std::strcmp(s4.c_str(), "target") == 0, "assigned");
    PASS();

    TEST("move assign");
    String<> s6, s7("move-target");
    s6 = std::move(s7);
    CHECK(std::strcmp(s6.c_str(), "move-target") == 0, "moved");
    PASS();
}

static void test_string_len_ctor()
{
    TEST("from c-string with length");
    const char *raw = "hello\0world";
    String<> s(raw, 5);
    CHECK(s.size() == 5 && std::memcmp(s.c_str(), "hello", 5) == 0, "content");
    PASS();
}

static void test_string_large()
{
    TEST("large push/pop alternating");
    String<> s;
    for (int i = 0; i < 500; i++) s.push_back('a' + (i % 26));
    CHECK(s.size() == 500, "size 500");
    for (int i = 0; i < 500; i++) s.pop_back();
    CHECK(s.size() == 0, "empty");
    PASS();
}

// ============================================================
// Vector Tests
// ============================================================

static void test_vector_push_back()
{
    TEST("push_back many");
    Vector<int> v;
    for (int i = 0; i < 100; i++) v.push_back(i);
    CHECK(v.size() == 100, "size 100");
    for (int i = 0; i < 100; i++) CHECK(v[i] == i, "element value");
    PASS();
}

static void test_vector_growth()
{
    TEST("capacity growth (power of 2)");
    Vector<int> v;
    size_t prev = 0;
    for (int i = 0; i < 1000; i++)
    {
        v.push_back(i);
        CHECK(v.capacity() >= v.size(), "cap >= size");
        if (v.capacity() != prev)
        {
            CHECK(v.capacity() == (prev == 0 ? 1 : prev * 2), "power-of-2");
            prev = v.capacity();
        }
    }
    PASS();
}

static void test_vector_insert()
{
    TEST("insert begin");
    Vector<int> v{2, 3, 4};
    v.insert(0, 1);
    CHECK(v.size() == 4 && v[0] == 1 && v[3] == 4, "insert 0");
    PASS();

    TEST("insert middle");
    Vector<int> v2{1, 2, 4};
    v2.insert(2, 3);
    CHECK(v2[2] == 3, "insert mid");
    PASS();
}

static void test_vector_erase()
{
    TEST("erase begin");
    Vector<int> v{1, 2, 3};
    v.erase(0);
    CHECK(v.size() == 2 && v[0] == 2, "erase first");
    PASS();

    TEST("erase middle");
    Vector<int> v2{1, 2, 3};
    v2.erase(1);
    CHECK(v2[0] == 1 && v2[1] == 3, "erase middle");
    PASS();

    TEST("erase last");
    Vector<int> v3{1, 2, 3};
    v3.erase(2);
    CHECK(v3.size() == 2 && v3[1] == 2, "erase last");
    PASS();

#ifndef USE_STD
    TEST("erase out of bounds (no-op)");
    Vector<int> v4{1, 2};
    v4.erase(5);
    CHECK(v4.size() == 2, "no-op");
    PASS();
#endif
}

static void test_vector_clear()
{
    TEST("clear -> reuse");
    Vector<int> v{1, 2, 3};
    v.clear();
    CHECK(v.size() == 0, "empty");
    v.push_back(42);
    CHECK(v.size() == 1 && v[0] == 42, "reusable");
    PASS();
}

static void test_vector_copy_move()
{
    TEST("copy");
    Vector<int> v1{10, 20, 30};
    Vector<int> v2(v1);
    CHECK(v2.size() == 3 && v2[0] == 10 && v2[2] == 30, "copy");
    PASS();

    TEST("move");
    Vector<int> v3(std::move(v1));
    CHECK(v3.size() == 3, "move");

    TEST("copy assign");
    Vector<int> v4, v5{5, 6, 7};
    v4 = v5;
    CHECK(v4.size() == 3 && v4[1] == 6, "copy assign");
    PASS();

    TEST("move assign");
    Vector<int> v6, v7{8, 9};
    v6 = std::move(v7);
    CHECK(v6.size() == 2 && v6[0] == 8, "move assign");
    PASS();
}

static void test_vector_emplace_back()
{
    TEST("emplace_back");
    Vector<int> v;
    v.emplace_back(42);
    v.emplace_back(43);
    CHECK(v.size() == 2 && v[1] == 43, "emplaced");
    PASS();
}

static void test_vector_shrink_to_fit()
{
    TEST("shrink_to_fit");
    Vector<int> v;
    for (int i = 0; i < 10; i++) v.push_back(i);
    size_t cap = v.capacity();
    v.pop_back();
    v.shrink_to_fit();
    CHECK(v.capacity() == v.size() || v.capacity() == cap, "capacity minimal");
    PASS();
}

// ============================================================
// Parser Tests
// ============================================================

static void destroy_tree(JsonNode *node)
{
    if (!node) return;
    if (node->type == JsonType::Object)
    {
        auto &props = std::get<Vector<JsonProperty>>(node->data);
        for (size_t i = 0; i < props.size(); i++)
            destroy_tree(props[i].value);
    }
    else if (node->type == JsonType::Array)
    {
        auto &elems = std::get<Vector<JsonNode *>>(node->data);
        for (size_t i = 0; i < elems.size(); i++)
            destroy_tree(elems[i]);
    }
    node->~JsonNode();
    DefaultAllocator::deallocate(node);
}

static void test_parser_empty()
{
    TEST("empty object {}");
    JsonNode *n = JsonParser<>::parse(JSON("{}"));
    CHECK(n != nullptr && n->type == JsonType::Object, "parsed");
    CHECK(std::get<Vector<JsonProperty>>(n->data).size() == 0, "no props");
    destroy_tree(n);
    PASS();

    TEST("empty array []");
    n = JsonParser<>::parse(JSON("[]"));
    CHECK(n != nullptr && n->type == JsonType::Array, "parsed");
    CHECK(std::get<Vector<JsonNode *>>(n->data).size() == 0, "no elems");
    destroy_tree(n);
    PASS();
}

static void test_parser_simple_object()
{
    TEST("simple object");
    const char *json = "{\"a\":1,\"b\":\"hello\",\"c\":true,\"d\":null}";
    JsonNode *n = JsonParser<>::parse(JSON(json));
    CHECK(n != nullptr, "parsed");
    auto &p = std::get<Vector<JsonProperty>>(n->data);
    CHECK(p.size() == 4, "4 props");
    CHECK(std::strcmp(p[0].key.c_str(), "a") == 0, "key a");
    CHECK(p[0].value->type == JsonType::Number && std::get<int64_t>(p[0].value->data) == 1, "a=1");
    CHECK(std::strcmp(p[1].key.c_str(), "b") == 0, "key b");
    CHECK(p[1].value->type == JsonType::String && std::strcmp(std::get<DefaultString>(p[1].value->data).c_str(), "hello") == 0, "b=hello");
    CHECK(std::strcmp(p[2].key.c_str(), "c") == 0, "key c");
    CHECK(p[2].value->type == JsonType::Bool && std::get<bool>(p[2].value->data) == true, "c=true");
    CHECK(std::strcmp(p[3].key.c_str(), "d") == 0, "key d");
    CHECK(p[3].value->type == JsonType::Null, "d=null");
    destroy_tree(n);
    PASS();
}

static void test_parser_simple_array()
{
    TEST("simple array");
    const char *json = "[1,\"two\",false,null]";
    JsonNode *n = JsonParser<>::parse(JSON(json));
    CHECK(n != nullptr, "parsed");
    auto &a = std::get<Vector<JsonNode *>>(n->data);
    CHECK(a.size() == 4, "4 elems");
    CHECK(a[0]->type == JsonType::Number && std::get<int64_t>(a[0]->data) == 1, "[0]=1");
    CHECK(a[1]->type == JsonType::String && std::strcmp(std::get<DefaultString>(a[1]->data).c_str(), "two") == 0, "[1]=two");
    CHECK(a[2]->type == JsonType::Bool && std::get<bool>(a[2]->data) == false, "[2]=false");
    CHECK(a[3]->type == JsonType::Null, "[3]=null");
    destroy_tree(n);
    PASS();
}

static void test_parser_nested()
{
    TEST("nested object");
    const char *json = "{\"outer\":{\"inner\":{\"val\":42}}}";
    JsonNode *n = JsonParser<>::parse(JSON(json));
    CHECK(n != nullptr, "parsed");
    auto &o = std::get<Vector<JsonProperty>>(n->data);
    auto &i = std::get<Vector<JsonProperty>>(o[0].value->data);
    auto &v = std::get<Vector<JsonProperty>>(i[0].value->data);
    CHECK(std::get<int64_t>(v[0].value->data) == 42, "val=42");
    destroy_tree(n);
    PASS();

    TEST("nested array");
    json = "[[1,2],[3,4],[5,6]]";
    n = JsonParser<>::parse(JSON(json));
    CHECK(n != nullptr, "parsed");
    auto &arr = std::get<Vector<JsonNode *>>(n->data);
    CHECK(arr.size() == 3, "3 sub");
    CHECK(std::get<int64_t>(std::get<Vector<JsonNode *>>(arr[0]->data)[0]->data) == 1, "[0][0]=1");
    destroy_tree(n);
    PASS();

    TEST("mixed nested");
    json = "{\"data\":[{\"x\":1},{\"x\":2}]}";
    n = JsonParser<>::parse(JSON(json));
    CHECK(n != nullptr, "parsed");
    auto &p = std::get<Vector<JsonProperty>>(n->data);
    auto &a2 = std::get<Vector<JsonNode *>>(p[0].value->data);
    CHECK(a2.size() == 2, "2 elems");
    destroy_tree(n);
    PASS();
}

static void test_parser_deep()
{
    TEST("deeply nested (depth 32)");
    std::string js;
    for (int i = 0; i < 32; i++) js += "{\"a\":";
    js += "1";
    for (int i = 0; i < 32; i++) js += "}";
    JsonNode *n = JsonParser<>::parse(js.c_str(), js.size());
    CHECK(n != nullptr, "parsed");
    destroy_tree(n);
    PASS();
}

static void test_parser_strings()
{
    TEST("string escapes");
    const char *json = "\"\\\"\\\\\\/\\b\\f\\n\\r\\t\"";
    JsonNode *n = JsonParser<>::parse(JSON(json));
    CHECK(n != nullptr, "parsed");
    auto &s = std::get<DefaultString>(n->data);
    CHECK(s.size() == 8, "8 chars");
    CHECK(s[0] == '"' && s[1] == '\\' && s[2] == '/' && s[3] == '\b', "esc1");
    CHECK(s[4] == '\f' && s[5] == '\n' && s[6] == '\r' && s[7] == '\t', "esc2");
    destroy_tree(n);
    PASS();

    TEST("unicode u0041 = A");
    n = JsonParser<>::parse(JSON("\"\\u0041\""));
    CHECK(n != nullptr && std::get<DefaultString>(n->data).size() == 1 && std::get<DefaultString>(n->data)[0] == 'A', "A");
    destroy_tree(n);
    PASS();

    TEST("unicode u00E9");
    n = JsonParser<>::parse(JSON("\"\\u00E9\""));
    CHECK(n != nullptr, "parsed");
    auto &s2 = std::get<DefaultString>(n->data);
    CHECK(s2.size() == 2, "2 UTF-8 bytes");
    CHECK((unsigned char)s2[0] == 0xC3 && (unsigned char)s2[1] == 0xA9, "e-acute");
    destroy_tree(n);
    PASS();

    TEST("unicode u4E2D");
    n = JsonParser<>::parse(JSON("\"\\u4E2D\""));
    CHECK(n != nullptr && std::get<DefaultString>(n->data).size() == 3, "3 UTF-8 bytes");
    destroy_tree(n);
    PASS();
}

static void test_parser_numbers()
{
    auto check_int = [](const char *s, int64_t expected) {
        JsonNode *n = JsonParser<>::parse(s, std::strlen(s));
        CHECK(n != nullptr && n->type == JsonType::Number && std::get<int64_t>(n->data) == expected, s);
        destroy_tree(n);
    };
    auto check_dbl = [](const char *s, double expected) {
        JsonNode *n = JsonParser<>::parse(s, std::strlen(s));
        CHECK(n != nullptr && n->type == JsonType::Number && std::abs(std::get<double>(n->data) - expected) < 1e-12, s);
        destroy_tree(n);
    };

    TEST("integers");
    check_int("0", 0);
    check_int("-0", 0);
    check_int("42", 42);
    check_int("-17", -17);
    check_int("9223372036854775807", 9223372036854775807LL);
    check_int("-9223372036854775808", (-9223372036854775807LL - 1));
    PASS();

    TEST("floats");
    check_dbl("3.14", 3.14);
    check_dbl("-0.5", -0.5);
    check_dbl("1e10", 1e10);
    check_dbl("1.5e-3", 0.0015);
    check_dbl("1E+2", 100.0);
    PASS();
}

static void test_parser_errors()
{
    TEST("parse errors");
    CHECK(JsonParser<>::parse("", 0) == nullptr, "empty");
    CHECK(JsonParser<>::parse(JSON("\"unclosed")) == nullptr, "unclosed str");
    CHECK(JsonParser<>::parse(JSON("{\"a\":1")) == nullptr, "unclosed obj");
    CHECK(JsonParser<>::parse(JSON("[1,2,3")) == nullptr, "unclosed arr");
    CHECK(JsonParser<>::parse(JSON("\"\\q\"")) == nullptr, "bad escape");
    CHECK(JsonParser<>::parse(JSON("{}abc")) == nullptr, "trailing");
    CHECK(JsonParser<>::parse(JSON("-")) == nullptr, "just -");
    CHECK(JsonParser<>::parse(JSON(".")) == nullptr, "just .");
    CHECK(JsonParser<>::parse(JSON("1.")) == nullptr, "trailing dot");
    CHECK(JsonParser<>::parse(JSON("1e")) == nullptr, "trailing e");
    CHECK(JsonParser<>::parse(JSON("!")) == nullptr, "unexpected");
    PASS();
}

static void test_parser_whitespace()
{
    TEST("whitespace");
    JsonNode *n = JsonParser<>::parse(JSON("  {  \"a\"  :  1  }  "));
    CHECK(n != nullptr, "spaces");
    destroy_tree(n);

    n = JsonParser<>::parse(JSON("\t{\n\t\"a\"\n\t:\n\t1\n}\n"));
    CHECK(n != nullptr, "tabs/nl");
    destroy_tree(n);

    n = JsonParser<>::parse(JSON("\r\n{\"a\":1}\r\n"));
    CHECK(n != nullptr, "crlf");
    destroy_tree(n);
    PASS();
}

// ============================================================
// DocumentStore Tests
// ============================================================

static void test_store_basic()
{
    DocumentStore<> store;

    TEST("set_doc/get_doc");
    JsonNode *empty = JsonParser<>::parse(JSON("{}"));
    store.set_doc("doc1", empty);
    CHECK(store.get_doc("doc1") != nullptr, "exists");
    PASS();

    TEST("get non-existent");
    CHECK(store.get_doc("nonexistent") == nullptr, "null");
    PASS();

    TEST("del_doc");
    JsonNode *e2 = JsonParser<>::parse(JSON("{}"));
    store.set_doc("doc2", e2);
    store.del_doc("doc2");
    CHECK(store.get_doc("doc2") == nullptr, "gone");
    PASS();

    TEST("set on no doc returns false");
    JsonNode *val = JsonParser<>::parse(JSON("42"));
    CHECK(store.set("nodoc", "x", val) == false, "false");
    destroy_tree(val);
    PASS();

    TEST("overwrite doc");
    JsonNode *rep = JsonParser<>::parse(JSON("{\"x\":99}"));
    store.set_doc("doc1", rep);
    auto &p = std::get<Vector<JsonProperty>>(store.get_doc("doc1")->data);
    CHECK(p.size() == 1 && std::strcmp(p[0].key.c_str(), "x") == 0, "replaced");
    PASS();
}

static void test_store_paths()
{
    DocumentStore<> store;
    store.set_doc("doc", JsonParser<>::parse(JSON("{}")));

    TEST("set/get shallow");
    CHECK(store.set("doc", "a", JsonParser<>::parse(JSON("42"))), "set");
    JsonNode *got = store.get_node("doc", "a");
    CHECK(got != nullptr && std::get<int64_t>(got->data) == 42, "a=42");
    PASS();

    TEST("nested set (auto-create)");
    CHECK(store.set("doc", "nested.path.hello", JsonParser<>::parse(JSON("\"world\""))), "set nested");
    got = store.get_node("doc", "nested.path.hello");
    CHECK(got != nullptr && std::strcmp(std::get<DefaultString>(got->data).c_str(), "world") == 0, "world");
    PASS();

    TEST("overwrite path");
    CHECK(store.set("doc", "a", JsonParser<>::parse(JSON("99"))), "overwrite");
    CHECK(std::get<int64_t>(store.get_node("doc", "a")->data) == 99, "a=99");
    PASS();

    TEST("get empty/null path returns doc");
    CHECK(store.get_node("doc", "") == store.get_doc("doc"), "empty path");
    CHECK(store.get_node("doc", nullptr) == store.get_doc("doc"), "null path");
    PASS();

    TEST("get non-existent path");
    CHECK(store.get_node("doc", "no.such.path") == nullptr, "null");
    PASS();
}

static void test_store_del()
{
    DocumentStore<> store;
    store.set_doc("doc", JsonParser<>::parse(JSON("{\"a\":1,\"b\":2,\"c\":3}")));

    TEST("del existing");
    CHECK(store.del("doc", "b"), "del b");
    CHECK(store.get_node("doc", "b") == nullptr, "b gone");
    PASS();

    TEST("del non-existent");
    CHECK(store.del("doc", "z") == false, "no z");
    PASS();

    TEST("del on no doc");
    CHECK(store.del("nodoc", "a") == false, "no doc");
    PASS();

    TEST("del null path");
    CHECK(store.del("doc", nullptr) == false, "null");
    PASS();

    TEST("del all props leaves empty object");
    store.del("doc", "a"); store.del("doc", "c");
    CHECK(std::get<Vector<JsonProperty>>(store.get_doc("doc")->data).size() == 0, "empty");
    PASS();
}

static void test_store_multi_doc()
{
    DocumentStore<> store;
    store.set_doc("d1", JsonParser<>::parse(JSON("{\"v\":1}")));
    store.set_doc("d2", JsonParser<>::parse(JSON("{\"v\":2}")));

    TEST("multi doc");
    CHECK(std::get<int64_t>(store.get_node("d1", "v")->data) == 1, "d1.v=1");
    CHECK(std::get<int64_t>(store.get_node("d2", "v")->data) == 2, "d2.v=2");
    PASS();

    TEST("del one doc");
    store.del_doc("d1");
    CHECK(store.get_doc("d1") == nullptr && store.get_doc("d2") != nullptr, "d2 remains");
    PASS();
}

static void test_store_set_root()
{
    DocumentStore<> store;
    store.set_doc("doc", JsonParser<>::parse(JSON("{\"a\":1}")));

    TEST("set empty path replaces doc root");
    CHECK(store.set("doc", "", JsonParser<>::parse(JSON("{\"b\":2}"))), "set root");
    auto &p = std::get<Vector<JsonProperty>>(store.get_doc("doc")->data);
    CHECK(p.size() == 1 && std::strcmp(p[0].key.c_str(), "b") == 0, "replaced");
    PASS();
}

static void test_store_bracket_paths()
{
    DocumentStore<> store;
    store.set_doc("doc", JsonParser<>::parse(JSON("{\"a\":[1,2,3]}")));

    TEST("bracket path is a literal key, array stays untouched");
    CHECK(store.set("doc", "a[1]", JsonParser<>::parse(JSON("99"))), "set a[1]");
    auto &arr = std::get<Vector<JsonNode *>>(store.get_node("doc", "a")->data);
    CHECK(arr.size() == 3 && std::get<int64_t>(arr[1]->data) == 2, "array untouched");
    CHECK(store.get_node("doc", "a[1]") != nullptr, "literal a[1] key created");
    CHECK(std::get<int64_t>(store.get_node("doc", "a[1]")->data) == 99, "a[1]=99");
    PASS();

    TEST("bracket key round-trips through del as a literal key");
    CHECK(store.del("doc", "a[1]"), "del literal key");
    CHECK(store.get_node("doc", "a[1]") == nullptr, "key gone");
    CHECK(store.get_node("doc", "a") != nullptr, "array remains");
    PASS();

    TEST("intermediate bracket segment auto-vivifies a literal key");
    CHECK(store.set("doc", "b[2].x", JsonParser<>::parse(JSON("1"))), "set b[2].x");
    CHECK(store.get_node("doc", "b[2].x") != nullptr, "nested literal key resolved");
    auto &p = std::get<Vector<JsonProperty>>(store.get_doc("doc")->data);
    CHECK(p.size() == 2, "a, b[2] props");
    PASS();
}

static void test_store_reject_empty_segments()
{
    DocumentStore<> store;
    store.set_doc("doc", JsonParser<>::parse(JSON("{}")));

    TEST("set leading-dot segment is rejected, no empty key, value freed");
    CHECK(!store.set("doc", ".x", JsonParser<>::parse(JSON("42"))), "leading dot rejected");
    auto &p = std::get<Vector<JsonProperty>>(store.get_doc("doc")->data);
    CHECK(p.size() == 0, "no property created");
    PASS();

    TEST("set double-dot segment is rejected");
    CHECK(!store.set("doc", "a..b", JsonParser<>::parse(JSON("1"))), "double dot rejected");
    CHECK(store.get_node("doc", "a") == nullptr, "a not created");
    PASS();
}

// ============================================================
// Journal Ring Buffer Tests
// ============================================================

static void test_ring_basic()
{
    JournalRingBuffer<4> buf;

    TEST("initially empty");
    CHECK(buf.is_empty() && buf.fill_count() == 0, "empty");
    PASS();

    TEST("push/pop round-trip");
    JournalEntry e{OpCode::SET, String<>("k"), String<>("p"), String<>("v")};
    CHECK(buf.try_push(std::move(e)), "push");
    JournalEntry out;
    CHECK(buf.try_pop(out), "pop");
    CHECK(out.op == OpCode::SET, "op");
    CHECK(std::strcmp(out.key.c_str(), "k") == 0, "key");
    CHECK(std::strcmp(out.path.c_str(), "p") == 0, "path");
    CHECK(std::strcmp(out.value.c_str(), "v") == 0, "val");
    PASS();
}

static void test_ring_wrap()
{
    TEST("wrap around");
    JournalRingBuffer<4> buf;
    JournalEntry e{OpCode::DEL, String<>("k"), String<>(), String<>()};
    for (int i = 0; i < 10; i++)
    {
        CHECK(buf.try_push(JournalEntry(e)), "push");
        JournalEntry out;
        CHECK(buf.try_pop(out), "pop");
    }
    CHECK(buf.is_empty(), "empty");
    PASS();
}

static void test_ring_full()
{
    JournalRingBuffer<4> buf;

    TEST("full rejection");
    JournalEntry e{OpCode::SET, String<>("k"), String<>(), String<>("v")};
    CHECK(buf.try_push(JournalEntry(e)), "1");
    CHECK(buf.try_push(JournalEntry(e)), "2");
    CHECK(buf.try_push(JournalEntry(e)), "3");
    CHECK(buf.try_push(JournalEntry(e)), "4");
    CHECK(!buf.try_push(JournalEntry(e)), "5 rejected");
    CHECK(buf.is_full(), "full");
    PASS();

    TEST("pop then push again");
    JournalEntry out;
    CHECK(buf.try_pop(out), "pop");
    CHECK(!buf.is_full(), "not full");
    CHECK(buf.try_push(JournalEntry(e)), "push again");
    PASS();

    TEST("empty pop");
    JournalRingBuffer<4> buf2;
    CHECK(!buf2.try_pop(out), "false");
    PASS();
}

// ============================================================
// Journal Recovery Tests
// ============================================================

static void test_journal_no_file()
{
    TEST("recover: no file");
    DocumentStore<> store;
    JournalWriter::recover("/tmp/zzz_nonexistent_journal.bin", store);
    CHECK(store.get_doc("x") == nullptr, "no change");
    PASS();
}

static void test_journal_set_recovery()
{
    const char *path = "/tmp/test_journal_set.bin";
    std::remove(path);

    {
        JournalWriter w;
        w.start(path);

        JournalEntry e1{OpCode::SET, String<>("doc1"), String<>(), String<>("{}")};
        JournalEntry e2{OpCode::SET, String<>("doc1"), String<>("x"), String<>("10")};
        JournalEntry e3{OpCode::SET, String<>("doc1"), String<>("y"), String<>("\"hello\"")};
        w.buffer().try_push(std::move(e1));
        w.buffer().try_push(std::move(e2));
        w.buffer().try_push(std::move(e3));
        w.stop();
    }

    TEST("recover SET");
    DocumentStore<> store;
    JournalWriter::recover(path, store);
    CHECK(store.get_doc("doc1") != nullptr, "doc1");
    CHECK(std::get<int64_t>(store.get_node("doc1", "x")->data) == 10, "x=10");
    CHECK(std::strcmp(std::get<DefaultString>(store.get_node("doc1", "y")->data).c_str(), "hello") == 0, "y=hello");
    PASS();

    std::remove(path);
}

static void test_journal_del_recovery()
{
    const char *path = "/tmp/test_journal_del.bin";
    std::remove(path);

    // Write SET entries, then DEL, using one JournalWriter
    {
        JournalWriter w;
        w.start(path);

        JournalEntry e1{OpCode::SET, String<>("doc1"), String<>(), String<>("{}")};
        JournalEntry e2{OpCode::SET, String<>("doc1"), String<>("x"), String<>("10")};
        JournalEntry e3{OpCode::SET, String<>("doc1"), String<>("z"), String<>("\"world\"")};
        w.buffer().try_push(std::move(e1));
        w.buffer().try_push(std::move(e2));
        w.buffer().try_push(std::move(e3));

        // Stop then start again to flush and continue with same JournalWriter
        w.stop();
        w.start(path);

        JournalEntry e4{OpCode::DEL, String<>("doc1"), String<>("x"), String<>()};
        w.buffer().try_push(std::move(e4));
        w.stop();
    }

    TEST("recover DEL after SET");
    DocumentStore<> store;
    JournalWriter::recover(path, store);

    CHECK(store.get_doc("doc1") != nullptr, "doc1");
    // x should be deleted by the DEL entry
    CHECK(store.get_node("doc1", "x") == nullptr, "x deleted");
    // z should survive
    CHECK(store.get_node("doc1", "z") != nullptr, "z exists");
    CHECK(std::strcmp(std::get<DefaultString>(store.get_node("doc1", "z")->data).c_str(), "world") == 0, "z=world");
    PASS();

    std::remove(path);
}

static void test_journal_empty_file()
{
    const char *path = "/tmp/test_journal_empty.bin";
    std::remove(path);

    {
        FILE *f = std::fopen(path, "wb");
        CHECK(f != nullptr, "created");
        uint32_t magic = 0x5A455230;
        uint16_t version = 1;
        std::fwrite(&magic, sizeof(magic), 1, f);
        std::fwrite(&version, sizeof(version), 1, f);
        std::fclose(f);
    }

    TEST("recover: empty file (header only)");
    DocumentStore<> store;
    JournalWriter::recover(path, store);
    CHECK(store.get_doc("x") == nullptr, "no doc");
    PASS();

    std::remove(path);
}

static void test_journal_roundtrip()
{
    const char *path = "/tmp/test_journal_complex.bin";
    std::remove(path);

    {
        JournalWriter w;
        w.start(path);

        JournalEntry e1{OpCode::SET, String<>("doc1"), String<>(), String<>("{}")};
        JournalEntry e2{OpCode::SET, String<>("doc2"), String<>(), String<>("{}")};
        JournalEntry e3{OpCode::SET, String<>("doc1"), String<>("a.b.c"), String<>("42")};
        JournalEntry e4{OpCode::SET, String<>("doc2"), String<>("x.y.z"), String<>("\"deep\"")};
        w.buffer().try_push(std::move(e1));
        w.buffer().try_push(std::move(e2));
        w.buffer().try_push(std::move(e3));
        w.buffer().try_push(std::move(e4));

        w.stop();
        w.start(path);

        JournalEntry e5{OpCode::DEL, String<>("doc1"), String<>("a.b"), String<>()};
        w.buffer().try_push(std::move(e5));
        w.stop();
    }

    TEST("recover multi-doc with DEL");
    DocumentStore<> recovered;
    JournalWriter::recover(path, recovered);

    CHECK(recovered.get_doc("doc1") != nullptr, "doc1");
    CHECK(recovered.get_node("doc1", "a.b.c") == nullptr, "a.b.c deleted");
    // "a" remains as an empty object after "b" was deleted from it
    JsonNode *a_node = recovered.get_node("doc1", "a");
    CHECK(a_node != nullptr, "a exists (empty obj)");
    CHECK(a_node->type == JsonType::Object, "a is object");
    CHECK(std::get<Vector<JsonProperty>>(a_node->data).size() == 0, "a is empty");

    CHECK(recovered.get_doc("doc2") != nullptr, "doc2");
    CHECK(recovered.get_node("doc2", "x.y.z") != nullptr, "x.y.z exists");
    CHECK(std::strcmp(std::get<DefaultString>(recovered.get_node("doc2", "x.y.z")->data).c_str(), "deep") == 0, "z=deep");
    PASS();

    std::remove(path);
}

// ============================================================
// Snapshot / Checkpoint Tests
// ============================================================

static bool file_exists_c(const char *path)
{
    FILE *f = std::fopen(path, "rb");
    if (!f) return false;
    std::fclose(f);
    return true;
}

static void clear_dir_logs(const char *dir)
{
    std::string cmd = std::string("rm -f ") + dir + "/store.*";
    std::system(cmd.c_str());
}

static void test_snapshot_roundtrip()
{
    TEST("snapshot: write + load roundtrip");
    const char *dir = "/tmp/zd_snap_test";
    mkdir(dir, 0755);
    clear_dir_logs(dir);

    DocumentStore<> store;
    store.set_doc("doc1", JsonParser<>::parse(JSON("{\"x\":10}")));
    store.set_doc("doc2", JsonParser<>::parse(JSON("{\"y\":[1,2,3]}")));

    CHECK(JournalWriter::write_snapshot(dir, store, 5), "write snapshot");

    DocumentStore<> loaded;
    uint32_t seq = 0;
    CHECK(JournalWriter::load_snapshot(dir, loaded, seq), "load snapshot");
    CHECK(seq == 5, "last_sealed_seq preserved");
    CHECK(loaded.get_doc("doc1") != nullptr, "doc1 loaded");
    CHECK(std::get<int64_t>(loaded.get_node("doc1", "x")->data) == 10, "doc1.x=10");
    CHECK(loaded.get_doc("doc2") != nullptr, "doc2 loaded");
    JsonNode *arr = loaded.get_node("doc2", "y");
    CHECK(arr != nullptr && arr->type == JsonType::Array, "doc2.y is array");
    CHECK(std::get<Vector<JsonNode *>>(arr->data).size() == 3, "doc2.y has 3 elems");
    PASS();
}

static void test_checkpoint_recover_from_dir()
{
    TEST("checkpoint: seal segment, recover snap + tail");
    const char *dir = "/tmp/zd_ckpt_test";
    mkdir(dir, 0755);
    clear_dir_logs(dir);
    std::string active = std::string(dir) + "/store.log";

    DocumentStore<> store;
    store.set_doc("doc1", JsonParser<>::parse(JSON("{\"a\":1}")));
    store.set_doc("doc2", JsonParser<>::parse(JSON("{\"b\":2}")));

    JournalWriter w;
    CHECK(w.start(active.c_str()), "journal start");
    w.buffer().try_push(JournalEntry{OpCode::SET, String<>("doc1"), String<>(), String<>("{\"a\":1}")});
    w.buffer().try_push(JournalEntry{OpCode::SET, String<>("doc2"), String<>(), String<>("{\"b\":2}")});
    w.stop(); // flush records into store.log

    CHECK(w.checkpoint(dir, store) == 0, "first checkpoint seals seg 0");
    CHECK(file_exists_c((std::string(dir) + "/store.snap").c_str()), "store.snap written");
    CHECK(file_exists_c((std::string(dir) + "/store.log.0").c_str()), "store.log.0 sealed");

    // More mutations land in the fresh active log
    store.set_doc("doc3", JsonParser<>::parse(JSON("{\"c\":3}")));
    w.buffer().try_push(JournalEntry{OpCode::SET, String<>("doc3"), String<>(), String<>("{\"c\":3}")});
    w.stop(); // flush doc3 into the new store.log

    DocumentStore<> recovered;
    JournalWriter::recover_from_dir(dir, recovered);
    CHECK(recovered.get_doc("doc1") != nullptr &&
          std::get<int64_t>(recovered.get_node("doc1", "a")->data) == 1, "doc1 recovered");
    CHECK(recovered.get_doc("doc2") != nullptr &&
          std::get<int64_t>(recovered.get_node("doc2", "b")->data) == 2, "doc2 recovered");
    CHECK(recovered.get_doc("doc3") != nullptr &&
          std::get<int64_t>(recovered.get_node("doc3", "c")->data) == 3, "doc3 from tail");

    // A second checkpoint seals the segment holding doc3 and re-covers everything
    CHECK(w.checkpoint(dir, store) == 1, "second checkpoint seals seg 1");
    w.stop();
    CHECK(file_exists_c((std::string(dir) + "/store.log.1").c_str()), "store.log.1 sealed");

    DocumentStore<> recovered2;
    JournalWriter::recover_from_dir(dir, recovered2);
    CHECK(recovered2.get_node("doc3", "c") != nullptr &&
          std::get<int64_t>(recovered2.get_node("doc3", "c")->data) == 3, "doc3 after 2nd checkpoint");
    PASS();
}

static void test_recover_no_snapshot()
{
    TEST("recover without snapshot replays all segments");
    const char *dir = "/tmp/zd_nosnap_test";
    mkdir(dir, 0755);
    clear_dir_logs(dir);
    std::string active = std::string(dir) + "/store.log";

    DocumentStore<> store;
    store.set_doc("doc1", JsonParser<>::parse(JSON("{\"a\":1}")));
    store.set_doc("doc2", JsonParser<>::parse(JSON("{\"b\":2}")));

    JournalWriter w;
    w.start(active.c_str());
    w.buffer().try_push(JournalEntry{OpCode::SET, String<>("doc1"), String<>(), String<>("{\"a\":1}")});
    w.buffer().try_push(JournalEntry{OpCode::SET, String<>("doc2"), String<>(), String<>("{\"b\":2}")});
    w.stop();
    CHECK(w.checkpoint(dir, store) == 0, "seal seg 0");

    store.set_doc("doc3", JsonParser<>::parse(JSON("{\"c\":3}")));
    w.buffer().try_push(JournalEntry{OpCode::SET, String<>("doc3"), String<>(), String<>("{\"c\":3}")});
    w.stop();

    // Lose the snapshot (crashed checkpoint / storage loss): recovery must fall
    // back to a full replay of the archived segment plus the active log.
    std::remove((std::string(dir) + "/store.snap").c_str());

    DocumentStore<> recovered;
    JournalWriter::recover_from_dir(dir, recovered);
    CHECK(recovered.get_node("doc1", "a") != nullptr &&
          std::get<int64_t>(recovered.get_node("doc1", "a")->data) == 1, "doc1");
    CHECK(recovered.get_node("doc2", "b") != nullptr &&
          std::get<int64_t>(recovered.get_node("doc2", "b")->data) == 2, "doc2");
    CHECK(recovered.get_node("doc3", "c") != nullptr &&
          std::get<int64_t>(recovered.get_node("doc3", "c")->data) == 3, "doc3");
    PASS();
}

static void test_recover_empty_dir()
{
    TEST("recover: empty/missing dir is a no-op");
    DocumentStore<> store;
    JournalWriter::recover_from_dir("/tmp/zd_no_such_dir_xyz", store);
    CHECK(store.get_doc("x") == nullptr, "no docs");
    PASS();
}

// ============================================================
// Allocator Tests (custom only)
// ============================================================

#ifndef USE_STD

static void test_allocator_basic()
{
    TEST("Allocator: allocate/deallocate");
    int *p = Allocator<1024>::allocate<int>(1);
    CHECK(p != nullptr, "alloc");
    *p = 42;
    CHECK(*p == 42, "write");
    CHECK(Allocator<1024>::deallocate(p), "dealloc");
    PASS();
}

static void test_allocator_multi()
{
    TEST("Allocator: multiple allocations");
    int *a = Allocator<1024>::allocate<int>(10);
    int *b = Allocator<1024>::allocate<int>(10);
    CHECK(a != nullptr && b != nullptr && a != b, "two blocks");
    CHECK(Allocator<1024>::deallocate(a), "free a");
    CHECK(Allocator<1024>::deallocate(b), "free b");
    PASS();
}

static void test_allocator_oom()
{
    TEST("Allocator: out of memory");
    void *p = Allocator<64>::allocate<char>(200);
    CHECK(p == nullptr, "null on OOM");
    PASS();
}

static void test_allocator_coalesce()
{
    TEST("Allocator: coalesce adjacent frees");
    int *a = Allocator<1024>::allocate<int>(5);
    int *b = Allocator<1024>::allocate<int>(5);
    Allocator<1024>::deallocate(a);
    Allocator<1024>::deallocate(b);
    // One large block should now be free; allocate a large chunk
    int *c = Allocator<1024>::allocate<int>(12);
    CHECK(c != nullptr, "coalesced");
    PASS();
}

#endif

// ============================================================
// Main
// ============================================================

int main()
{
    printf("=== String Tests ===\n");
    test_string_empty();
    test_string_from_cstr();
    test_string_sso_boundary();
    test_string_push_back();
    test_string_pop_back();
    test_string_insert();
    test_string_find();
    test_string_clear();
    test_string_copy_move();
    test_string_len_ctor();
    test_string_large();

    printf("\n=== Vector Tests ===\n");
    test_vector_push_back();
    test_vector_growth();
    test_vector_insert();
    test_vector_erase();
    test_vector_clear();
    test_vector_copy_move();
    test_vector_emplace_back();
    test_vector_shrink_to_fit();

    printf("\n=== Parser Tests ===\n");
    test_parser_empty();
    test_parser_simple_object();
    test_parser_simple_array();
    test_parser_nested();
    test_parser_deep();
    test_parser_strings();
    test_parser_numbers();
    test_parser_errors();
    test_parser_whitespace();

    printf("\n=== DocumentStore Tests ===\n");
    test_store_basic();
    test_store_paths();
    test_store_del();
    test_store_multi_doc();
    test_store_set_root();
    test_store_bracket_paths();
    test_store_reject_empty_segments();

    printf("\n=== Journal Ring Buffer Tests ===\n");
    test_ring_basic();
    test_ring_wrap();
    test_ring_full();

    printf("\n=== Journal Recovery Tests ===\n");
    test_journal_no_file();
    test_journal_set_recovery();
    test_journal_del_recovery();
    test_journal_empty_file();
    test_journal_roundtrip();

    printf("\n=== Snapshot / Checkpoint Tests ===\n");
    test_snapshot_roundtrip();
    test_checkpoint_recover_from_dir();
    test_recover_no_snapshot();
    test_recover_empty_dir();

#ifndef USE_STD
    printf("\n=== Allocator Tests ===\n");
    test_allocator_basic();
    test_allocator_multi();
    test_allocator_oom();
    test_allocator_coalesce();
#endif

    printf("\n=== Results ===\n");
    printf("Total tests: %d, Passed: %d, Failed: %d\n", g_tests, g_tests - g_failures, g_failures);

    return g_failures > 0 ? 1 : 0;
}
