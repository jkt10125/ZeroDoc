#pragma once

#include <cstdint>

enum class JsonType : uint8_t
{
    Null = 0,
    Bool,
    Number,
    String,
    Array,
    Object
};

struct JsonNode;
