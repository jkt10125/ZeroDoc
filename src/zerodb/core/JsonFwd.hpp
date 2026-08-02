#include <cstdint>

ZERODB_CORE_BEGIN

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

ZERODB_CORE_END
