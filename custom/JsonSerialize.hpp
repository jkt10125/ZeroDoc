#pragma once

#include "JsonNode.hpp"
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <cstdint>

struct Buf {
    char *data;
    size_t cap;
    size_t len;

    static Buf make(size_t initial) {
        Buf b;
        b.data = (char *)std::malloc(initial);
        b.cap = b.data ? initial : 0;
        b.len = 0;
        return b;
    }

    void grow(size_t needed) {
        if (len + needed <= cap) return;
        size_t new_cap = cap ? cap * 2 : 64;
        while (len + needed > new_cap) new_cap *= 2;
        data = (char *)std::realloc(data, new_cap);
        cap = new_cap;
    }

    void append(const char *s, size_t n) {
        grow(n);
        std::memcpy(data + len, s, n);
        len += n;
    }

    void append(char c) {
        grow(1);
        data[len++] = c;
    }

    void append_str(const char *s, size_t n) {
        append('"');
        for (size_t i = 0; i < n; i++) {
            unsigned char c = (unsigned char)s[i];
            switch (c) {
            case '"':  append('\\'); append('"'); break;
            case '\\': append('\\'); append('\\'); break;
            case '\n': append('\\'); append('n'); break;
            case '\t': append('\\'); append('t'); break;
            case '\r': append('\\'); append('r'); break;
            default:
                if (c < 0x20) {
                    char esc[8];
                    int m = snprintf(esc, sizeof(esc), "\\u%04x", c);
                    append(esc, (size_t)m);
                } else {
                    append((char)c);
                }
                break;
            }
        }
        append('"');
    }

    void append_num(int64_t v) {
        char tmp[32];
        int n = snprintf(tmp, sizeof(tmp), "%ld", v);
        append(tmp, (size_t)n);
    }

    void append_num(double v) {
        char tmp[32];
        int n = snprintf(tmp, sizeof(tmp), "%g", v);
        append(tmp, (size_t)n);
    }

    char *release(size_t *out_len) {
        grow(1);
        data[len] = '\0';
        if (out_len) *out_len = len;
        char *ret = data;
        data = nullptr;
        cap = 0;
        len = 0;
        return ret;
    }

    ~Buf() { std::free(data); }
};

static void serialize_node(Buf &b, JsonNode *node) {
    if (!node) { b.append("null", 4); return; }
    switch (node->type) {
    case JsonType::Null:   b.append("null", 4); break;
    case JsonType::Bool:   b.append(std::get<bool>(node->data) ? "true" : "false", std::get<bool>(node->data) ? 4 : 5); break;
    case JsonType::Number:
        if (std::holds_alternative<int64_t>(node->data))
            b.append_num(std::get<int64_t>(node->data));
        else
            b.append_num(std::get<double>(node->data));
        break;
    case JsonType::String:
        b.append_str(std::get<DefaultString>(node->data).c_str(),
                     std::get<DefaultString>(node->data).size());
        break;
    case JsonType::Array: {
        b.append('[');
        auto &arr = std::get<Vector<JsonNode *>>(node->data);
        for (size_t i = 0; i < arr.size(); i++) {
            if (i) b.append(',');
            serialize_node(b, arr[i]);
        }
        b.append(']');
        break;
    }
    case JsonType::Object: {
        b.append('{');
        auto &props = std::get<Vector<JsonProperty>>(node->data);
        for (size_t i = 0; i < props.size(); i++) {
            if (i) b.append(',');
            b.append_str(props[i].key.c_str(), props[i].key.size());
            b.append(':');
            serialize_node(b, props[i].value);
        }
        b.append('}');
        break;
    }
    }
}

static char *serialize_fast(JsonNode *node, size_t *out_len) {
    Buf b = Buf::make(256);
    serialize_node(b, node);
    return b.release(out_len);
}
