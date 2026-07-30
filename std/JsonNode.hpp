#pragma once

#include "JsonFwd.hpp"
#include "String.hpp"
#include "Vector.hpp"

#include <variant>
#include <cstdint>

using DefaultString = String<>;

struct JsonProperty
{
    DefaultString key;
    JsonNode *value;
    uint32_t key_hash;
};

struct alignas(64) JsonNode
{
    JsonType type{JsonType::Null};

    std::variant<
        std::monostate,
        bool,
        double,
        int64_t,
        DefaultString,
        Vector<JsonNode *>,
        Vector<JsonProperty>
    > data;

    JsonNode() = default;

    explicit JsonNode(JsonType t) : type(t)
    {
        switch (t)
        {
        case JsonType::Null:   data = std::monostate{}; break;
        case JsonType::Bool:   data = false; break;
        case JsonType::Number: data = 0.0; break;
        case JsonType::String: data = String{}; break;
        case JsonType::Array:  data = Vector<JsonNode *>{}; break;
        case JsonType::Object: data = Vector<JsonProperty>{}; break;
        }
    }
};
