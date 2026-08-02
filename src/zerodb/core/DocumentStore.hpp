#include <cstring>
#include <cstdlib>
#include <string>

ZERODB_CORE_BEGIN

template <typename Alloc = DefaultAllocator>
class DocumentStore
{
    struct Entry
    {
        String<> key;
        JsonNode *root;
    };

public:
    DocumentStore() = default;

    ~DocumentStore()
    {
        for (size_t i = 0; i < m_index.size(); i++)
        {
            destroy_tree(m_index[i].root);
        }
    }

    void set_doc(const char *key, JsonNode *doc)
    {
        for (size_t i = 0; i < m_index.size(); i++)
        {
            if (m_index[i].key.size() == strlen(key) &&
                std::memcmp(m_index[i].key.c_str(), key, m_index[i].key.size()) == 0)
            {
                destroy_tree(m_index[i].root);
                m_index[i].root = doc;
                return;
            }
        }
        String<> k(key);
        m_index.push_back({std::move(k), doc});
    }

    JsonNode *get_doc(const char *key)
    {
        for (size_t i = 0; i < m_index.size(); i++)
        {
            if (m_index[i].key.size() == strlen(key) &&
                std::memcmp(m_index[i].key.c_str(), key, m_index[i].key.size()) == 0)
            {
                return m_index[i].root;
            }
        }
        return nullptr;
    }

    void del_doc(const char *key)
    {
        for (size_t i = 0; i < m_index.size(); i++)
        {
            if (m_index[i].key.size() == strlen(key) &&
                std::memcmp(m_index[i].key.c_str(), key, m_index[i].key.size()) == 0)
            {
                destroy_tree(m_index[i].root);
                m_index.erase(i);
                return;
            }
        }
    }

    bool set(const char *key, const char *path, JsonNode *value)
    {
        JsonNode *doc = get_doc(key);
        if (!doc) return false;
        if (!path || !*path || (path[0] == '$' && path[1] == '\0'))
        {
            set_doc(key, value);
            return true;
        }
        if (path[0] == '$')
        {
            if (path[1] == '.') path += 2;
            else path += 1;
            if (!*path) { set_doc(key, value); return true; }
        }
        return resolve_for_set(doc, path, value);
    }

    JsonNode *get_node(const char *key, const char *path)
    {
        JsonNode *doc = get_doc(key);
        if (!doc) return nullptr;
        if (!path || !*path || (path[0] == '$' && path[1] == '\0')) return doc;
        if (path[0] == '$')
        {
            if (path[1] == '.') path += 2;
            else path += 1;
            if (!*path) return doc;
        }
        return resolve(doc, path);
    }

    std::string get(const char *key, const char *path)
    {
        JsonNode *node = get_node(key, path);
        if (!node) return "null";
        size_t slen;
        char *s = serialize_fast(node, &slen);
        std::string result(s, slen);
        std::free(s);
        return result;
    }

    bool del(const char *key, const char *path)
    {
        JsonNode *doc = get_doc(key);
        if (!doc || !path || !*path) return false;
        if (path[0] == '$' && path[1] == '\0')
        {
            del_doc(key);
            return true;
        }
        if (path[0] == '$')
        {
            if (path[1] == '.') path += 2;
            else path += 1;
        }
        if (!*path) { del_doc(key); return true; }
        return resolve_for_del(doc, path);
    }

    size_t doc_count() const
    {
        return m_index.size();
    }

    // Serialize every document to JSON. `fn(key, key_len, json, json_len)`
    // is invoked with a JSON string that is owned by the callee and valid
    // only for the duration of the call. The store must not be mutated while
    // this runs (the caller serializes between command batches).
    template <typename Fn>
    void for_each_doc(Fn &&fn) const
    {
        for (size_t i = 0; i < m_index.size(); i++)
        {
            size_t slen;
            char *s = serialize_fast(m_index[i].root, &slen);
            fn(m_index[i].key.c_str(), m_index[i].key.size(), s, slen);
            std::free(s);
        }
    }

private:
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

    static JsonNode *make_node(JsonType type)
    {
        void *mem = Alloc::template allocate<JsonNode>(1);
        return new (mem) JsonNode(type);
    }

    static String<> make_key(const char *s, size_t len)
    {
        String<> k;
        for (size_t i = 0; i < len; i++) k.push_back(s[i]);
        return k;
    }

    static bool key_match(const char *a, size_t a_len, const char *b)
    {
        size_t b_len = strlen(b);
        return a_len == b_len && std::memcmp(a, b, a_len) == 0;
    }

    static size_t segment_len(const char *path)
    {
        const char *dot = static_cast<const char *>(std::strchr(path, '.'));
        return dot ? static_cast<size_t>(dot - path) : std::strlen(path);
    }

    static const char *next_segment(const char *path)
    {
        const char *dot = std::strchr(path, '.');
        return dot ? dot + 1 : nullptr;
    }

    static JsonNode *find_prop(JsonNode *obj, const char *name, size_t name_len)
    {
        if (obj->type != JsonType::Object) return nullptr;
        auto &props = std::get<Vector<JsonProperty>>(obj->data);
        uint32_t h = fnv1a_hash(name, name_len);
        for (size_t i = 0; i < props.size(); i++)
        {
            if (props[i].key_hash == h &&
                props[i].key.size() == name_len &&
                std::memcmp(props[i].key.c_str(), name, name_len) == 0)
            {
                return props[i].value;
            }
        }
        return nullptr;
    }

    static bool is_array_index(const char *seg, size_t len, size_t &idx)
    {
        const char *s = seg;
        const char *e = seg + len;
        if (len > 0 && seg[0] == '[') { s++; if (len > 1 && seg[len-1] == ']') e--; }
        if (s >= e) return false;
        idx = 0;
        for (; s < e; s++)
        {
            if (*s < '0' || *s > '9') return false;
            idx = idx * 10 + (size_t)(*s - '0');
        }
        return true;
    }

    static JsonNode *resolve_segment(JsonNode *node, const char *seg, size_t len)
    {
        if (!node) return nullptr;
        size_t idx;
        if (is_array_index(seg, len, idx) && node->type == JsonType::Array)
        {
            auto &arr = std::get<Vector<JsonNode *>>(node->data);
            return (idx < arr.size()) ? arr[idx] : nullptr;
        }
        JsonNode *n = find_prop(node, seg, len);
        if (n) return n;
        const char *brk = static_cast<const char *>(std::memchr(seg, '[', len));
        if (brk)
        {
            size_t p_len = static_cast<size_t>(brk - seg);
            n = find_prop(node, seg, p_len);
            if (!n) return nullptr;
            const char *i_start = brk + 1;
            size_t i_len = len - p_len - 1;
            if (i_len > 0 && i_start[i_len - 1] == ']') i_len--;
            if (is_array_index(i_start, i_len, idx) && n->type == JsonType::Array)
            {
                auto &arr = std::get<Vector<JsonNode *>>(n->data);
                return (idx < arr.size()) ? arr[idx] : nullptr;
            }
        }
        return nullptr;
    }

    static JsonNode *resolve(JsonNode *node, const char *path)
    {
        while (node && path && *path)
        {
            size_t len = segment_len(path);
            node = resolve_segment(node, path, len);
            path = next_segment(path);
        }
        return node;
    }

    // Returns true if `value` was attached to the tree, false if the path
    // could not be resolved (in which case `value` is released by this
    // function; the caller must not use it afterwards).
    static bool resolve_for_set(JsonNode *node, const char *path, JsonNode *value)
    {
        while (node && path && *path)
        {
            size_t len = segment_len(path);
            const char *rest = next_segment(path);

            if (!rest)
            {
                if (node->type == JsonType::Array)
                {
                    size_t idx;
                    if (is_array_index(path, len, idx))
                    {
                        auto &arr = std::get<Vector<JsonNode *>>(node->data);
                        if (idx < arr.size())
                        {
                            destroy_tree(arr[idx]);
                            arr[idx] = value;
                            return true;
                        }
                    }
                    destroy_tree(value); // out-of-bounds index / named segment on an array
                    return false;
                }
                if (node->type != JsonType::Object)
                {
                    destroy_tree(value); // leaf node can't host a property
                    return false;
                }
                auto &props = std::get<Vector<JsonProperty>>(node->data);
                bool found = false;
                for (size_t i = 0; i < props.size(); i++)
                {
                    if (props[i].key.size() == len &&
                        std::memcmp(props[i].key.c_str(), path, len) == 0)
                    {
                        destroy_tree(props[i].value);
                        props[i].value = value;
                        found = true;
                        break;
                    }
                }
                if (!found)
                {
                    DefaultString k = make_key(path, len);
                    uint32_t h = fnv1a_hash(k.c_str(), k.size());
                    props.push_back({std::move(k), value, h});
                }
                return true;
            }

            JsonNode *child = resolve_segment(node, path, len);
            if (!child)
            {
                if (node->type != JsonType::Object)
                {
                    destroy_tree(value); // can't descend into a leaf node
                    return false;
                }
                child = make_node(JsonType::Object);
                auto &props = std::get<Vector<JsonProperty>>(node->data);
                DefaultString k = make_key(path, len);
                uint32_t h = fnv1a_hash(k.c_str(), k.size());
                props.push_back({std::move(k), child, h});
            }
            node = child;
            path = rest;
        }
        return true;
    }

    static bool resolve_for_del(JsonNode *node, const char *path)
    {
        while (node && path && *path)
        {
            size_t len = segment_len(path);
            const char *rest = next_segment(path);

            if (!rest)
            {
                if (node->type == JsonType::Array)
                {
                    size_t idx;
                    if (is_array_index(path, len, idx))
                    {
                        auto &arr = std::get<Vector<JsonNode *>>(node->data);
                        if (idx < arr.size())
                        {
                            destroy_tree(arr[idx]);
                            arr.erase(idx);
                            return true;
                        }
                    }
                    return false;
                }
                if (node->type != JsonType::Object) return false;
                auto &props = std::get<Vector<JsonProperty>>(node->data);
                for (size_t i = 0; i < props.size(); i++)
                {
                    if (props[i].key.size() == len &&
                        std::memcmp(props[i].key.c_str(), path, len) == 0)
                    {
                        destroy_tree(props[i].value);
                        props.erase(i);
                        return true;
                    }
                }
                return false;
            }

            node = resolve_segment(node, path, len);
            path = rest;
        }
        return false;
    }

    Vector<Entry> m_index;
};

ZERODB_CORE_END
