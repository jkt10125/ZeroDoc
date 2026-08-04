#include <charconv>
#include <cstring>
#include <cstdint>
#include <limits>
#include <system_error>

ZERODB_CORE_BEGIN

static inline uint32_t fnv1a_hash(const char *s, size_t len)
{
    uint32_t h = 0x811c9dc5u;
    for (size_t i = 0; i < len; i++)
    {
        h ^= (unsigned char)s[i];
        h *= 0x01000193u;
    }
    return h;
}

template <typename Alloc = DefaultAllocator>
struct JsonParser
{
    struct State
    {
        const char *pos;
        const char *end;
        size_t line;
        size_t column;
        const char *error;
    };

    static JsonNode *parse(const char *json, size_t len)
    {
        State s{json, json + len, 1, 1, nullptr};
        skip_whitespace(s);
        if (s.pos >= s.end)
        {
            s.error = "Unexpected end of input";
            return nullptr;
        }
        JsonNode *root = parse_value(s);
        if (s.error) { destroy_tree(root); return nullptr; }
        skip_whitespace(s);
        if (s.pos < s.end)
        {
            s.error = "Unexpected trailing content";
            destroy_tree(root);
            return nullptr;
        }
        return root;
    }

private:
    static bool is_whitespace(char c)
    {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    }

    static void skip_whitespace(State &s)
    {
        while (s.pos < s.end && is_whitespace(*s.pos))
        {
            if (*s.pos == '\n') { s.line++; s.column = 1; }
            else { s.column++; }
            s.pos++;
        }
    }

    static char peek(State &s)
    {
        if (s.pos >= s.end) return '\0';
        return *s.pos;
    }

    static char advance(State &s)
    {
        if (s.pos >= s.end) { set_error(s, "Unexpected end of input"); return '\0'; }
        char c = *s.pos;
        s.pos++;
        s.column++;
        return c;
    }

    static void set_error(State &s, const char *msg)
    {
        if (!s.error) s.error = msg;
    }

    static uint8_t hex_val(char c)
    {
        if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return static_cast<uint8_t>(c - 'A' + 10);
        return 0;
    }

    static JsonNode *make_node(JsonType type)
    {
        void *mem = Alloc::template allocate<JsonNode>(1);
        return new (mem) JsonNode(type);
    }

    // Release a (possibly partially-built) tree. Used to avoid leaking the
    // partial tree when parse() bails out on malformed or trailing input.
    static void destroy_tree(JsonNode *node)
    {
        if (!node) return;
        switch (node->type)
        {
        case JsonType::Object:
        {
            auto &props = std::get<Vector<JsonProperty>>(node->data);
            for (size_t i = 0; i < props.size(); i++)
            {
                destroy_tree(props[i].value);
            }
            break;
        }
        case JsonType::Array:
        {
            auto &elems = std::get<Vector<JsonNode *>>(node->data);
            for (size_t i = 0; i < elems.size(); i++)
            {
                destroy_tree(elems[i]);
            }
            break;
        }
        default:
            break;
        }
        node->~JsonNode();
        Alloc::deallocate(node);
    }

    static JsonNode *parse_value(State &s)
    {
        skip_whitespace(s);
        char c = peek(s);
        switch (c)
        {
        case '{': return parse_object(s);
        case '[': return parse_array(s);
        case '"': return parse_string_node(s);
        case 't': case 'f': return parse_bool(s);
        case 'n': return parse_null(s);
        case '-': case '0': case '1': case '2': case '3': case '4':
        case '5': case '6': case '7': case '8': case '9':
            return parse_number(s);
        default:
            set_error(s, "Unexpected character");
            return nullptr;
        }
    }

    static JsonNode *parse_object(State &s)
    {
        advance(s);
        JsonNode *node = make_node(JsonType::Object);
        auto &props = std::get<Vector<JsonProperty>>(node->data);

        skip_whitespace(s);
        if (peek(s) == '}') { advance(s); return node; }

        while (true)
        {
            skip_whitespace(s);
            if (peek(s) != '"') { set_error(s, "Expected string key"); return node; }
            String<> key = parse_string(s);
            if (s.error) return node;
            skip_whitespace(s);
            if (advance(s) != ':') { set_error(s, "Expected ':'"); return node; }
            skip_whitespace(s);
            JsonNode *val = parse_value(s);
            if (s.error) return node;
            { uint32_t h = fnv1a_hash(key.c_str(), key.size()); props.push_back({std::move(key), val, h}); }
            skip_whitespace(s);
            char c = advance(s);
            if (c == '}') break;
            if (c != ',') { set_error(s, "Expected ',' or '}'"); return node; }
        }
        return node;
    }

    static JsonNode *parse_array(State &s)
    {
        advance(s);
        JsonNode *node = make_node(JsonType::Array);
        auto &elements = std::get<Vector<JsonNode *>>(node->data);

        skip_whitespace(s);
        if (peek(s) == ']') { advance(s); return node; }

        while (true)
        {
            skip_whitespace(s);
            JsonNode *val = parse_value(s);
            if (s.error) return node;
            elements.push_back(val);
            skip_whitespace(s);
            char c = advance(s);
            if (c == ']') break;
            if (c != ',') { set_error(s, "Expected ',' or ']'"); return node; }
        }
        return node;
    }

    static String<> parse_string(State &s)
    {
        advance(s);
        String<> result;
        while (s.pos < s.end)
        {
            char c = advance(s);
            if (c == '"') return result;
            if (c == '\\')
            {
                if (s.pos >= s.end) { set_error(s, "Unexpected end in string escape"); return result; }
                char esc = advance(s);
                switch (esc)
                {
                case '"':  result.push_back('"'); break;
                case '\\': result.push_back('\\'); break;
                case '/':  result.push_back('/'); break;
                case 'b':  result.push_back('\b'); break;
                case 'f':  result.push_back('\f'); break;
                case 'n':  result.push_back('\n'); break;
                case 'r':  result.push_back('\r'); break;
                case 't':  result.push_back('\t'); break;
                case 'u':
                {
                    uint16_t cp = 0;
                    for (int i = 0; i < 4; i++)
                    {
                        if (s.pos >= s.end) { set_error(s, "Unexpected end in unicode escape"); return result; }
                        cp = static_cast<uint16_t>((cp << 4) + hex_val(advance(s)));
                    }
                    if (cp < 0x80)
                        result.push_back(static_cast<char>(cp));
                    else if (cp < 0x800)
                    {
                        result.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        result.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    else
                    {
                        result.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        result.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        result.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default:
                    set_error(s, "Invalid escape sequence");
                    return result;
                }
            }
            else
            {
                result.push_back(c);
            }
        }
        set_error(s, "Unterminated string");
        return result;
    }

    static JsonNode *parse_string_node(State &s)
    {
        String<> str = parse_string(s);
        if (s.error) return nullptr;
        JsonNode *node = make_node(JsonType::String);
        node->data = std::move(str);
        return node;
    }

    static JsonNode *parse_bool(State &s)
    {
        if (peek(s) == 't')
        {
            if (s.end - s.pos >= 4 && s.pos[0] == 't' && s.pos[1] == 'r' && s.pos[2] == 'u' && s.pos[3] == 'e')
            {
                s.pos += 4; s.column += 4;
                JsonNode *node = make_node(JsonType::Bool);
                node->data = true;
                return node;
            }
        }
        else
        {
            if (s.end - s.pos >= 5 && s.pos[0] == 'f' && s.pos[1] == 'a' && s.pos[2] == 'l' && s.pos[3] == 's' && s.pos[4] == 'e')
            {
                s.pos += 5; s.column += 5;
                JsonNode *node = make_node(JsonType::Bool);
                node->data = false;
                return node;
            }
        }
        set_error(s, "Invalid value");
        return nullptr;
    }

    static JsonNode *parse_null(State &s)
    {
        if (s.end - s.pos >= 4 && s.pos[0] == 'n' && s.pos[1] == 'u' && s.pos[2] == 'l' && s.pos[3] == 'l')
        {
            s.pos += 4; s.column += 4;
            return make_node(JsonType::Null);
        }
        set_error(s, "Invalid value");
        return nullptr;
    }

    static JsonNode *parse_number(State &s)
    {
        const char *start = s.pos;
        bool is_float = false;

        if (peek(s) == '-') advance(s);

        if (peek(s) == '0') advance(s);
        else if (peek(s) >= '1' && peek(s) <= '9')
        {
            while (s.pos < s.end && *s.pos >= '0' && *s.pos <= '9') advance(s);
        }
        else
        {
            set_error(s, "Invalid number");
            return nullptr;
        }

        if (peek(s) == '.')
        {
            is_float = true;
            advance(s);
            if (s.pos >= s.end || *s.pos < '0' || *s.pos > '9')
            {
                set_error(s, "Invalid number");
                return nullptr;
            }
            while (s.pos < s.end && *s.pos >= '0' && *s.pos <= '9') advance(s);
        }

        if (peek(s) == 'e' || peek(s) == 'E')
        {
            is_float = true;
            advance(s);
            if (peek(s) == '+' || peek(s) == '-') advance(s);
            if (s.pos >= s.end || *s.pos < '0' || *s.pos > '9')
            {
                set_error(s, "Invalid number");
                return nullptr;
            }
            while (s.pos < s.end && *s.pos >= '0' && *s.pos <= '9') advance(s);
        }

        const char *end = s.pos;
        JsonNode *node = nullptr;

        if (is_float)
        {
            double val = 0;
            std::from_chars_result res = std::from_chars(start, end, val);
            if (res.ec != std::errc{} ||
                val == std::numeric_limits<double>::infinity() ||
                val == -std::numeric_limits<double>::infinity())
            {
                set_error(s, "Number out of range");
                return nullptr;
            }
            node = make_node(JsonType::Number);
            node->data = val;
        }
        else
        {
            int64_t val = 0;
            std::from_chars_result res = std::from_chars(start, end, val);
            if (res.ec != std::errc{})
            {
                set_error(s, "Number out of range");
                return nullptr;
            }
            node = make_node(JsonType::Number);
            node->data = val;
        }
        return node;
    }
};

ZERODB_CORE_END
