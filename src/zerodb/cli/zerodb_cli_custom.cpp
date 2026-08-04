#include "zerodb/custom/all.hpp"
using namespace zerodb::custom;
#include <cstdio>
#include <cstring>

static const char *skip_spaces(const char *p)
{
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static void run_repl()
{
    DocumentStore<> store;
    JournalWriter journal;
    bool journal_active = false;

    fprintf(stdout, "ZeroDB CLI (custom variant). Type QUIT to exit.\n");
    fflush(stdout);

    char line[4096];
    while (true)
    {
        fprintf(stdout, "> ");
        fflush(stdout);

        if (!std::fgets(line, sizeof(line), stdin)) break;
        size_t len = std::strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';

        const char *p = skip_spaces(line);
        if (*p == '\0' || *p == '#') continue;

        if (std::strncmp(p, "QUIT", 4) == 0 || std::strncmp(p, "EXIT", 4) == 0) break;

        if (std::strncmp(p, "HELP", 4) == 0)
        {
            fprintf(stdout, "Commands:\n");
            fprintf(stdout, "  JSON.SET <key> <path> <json-value>\n");
            fprintf(stdout, "  JSON.GET <key> [path]\n");
            fprintf(stdout, "  JSON.DEL <key> <path>\n");
            fprintf(stdout, "  JSON.TYPE <key> [path]\n");
            fprintf(stdout, "  JOURNAL.START <path>\n");
            fprintf(stdout, "  JOURNAL.STOP\n");
            fprintf(stdout, "  QUIT\n");
            continue;
        }

        if (std::strncmp(p, "JOURNAL.START ", 14) == 0)
        {
            const char *path = skip_spaces(p + 14);
            if (journal_active) journal.stop();
            journal_active = journal.start(path);
            fprintf(stdout, "%s\n", journal_active ? "OK" : "FAIL");
            continue;
        }

        if (std::strncmp(p, "JOURNAL.STOP", 12) == 0)
        {
            if (journal_active) { journal.stop(); journal_active = false; }
            fprintf(stdout, "OK\n");
            continue;
        }

        if (std::strncmp(p, "JSON.SET ", 9) == 0)
        {
            p = skip_spaces(p + 9);
            // Parse key (up to first space)
            const char *key_start = p;
            while (*p && *p != ' ') p++;
            if (key_start == p) { fprintf(stdout, "ERR: missing key\n"); continue; }
            String<> key(key_start, static_cast<size_t>(p - key_start));

            p = skip_spaces(p);
            const char *path_start = p;
            while (*p && *p != ' ') p++;
            if (path_start == p) { fprintf(stdout, "ERR: missing path\n"); continue; }
            String<> path_str(path_start, static_cast<size_t>(p - path_start));

            p = skip_spaces(p);
            if (*p == '\0') { fprintf(stdout, "ERR: missing value\n"); continue; }
            const char *val_start = p;

            JsonNode *val = JsonParser<>::parse(val_start, std::strlen(val_start));
            if (!val) { fprintf(stdout, "ERR: invalid JSON value\n"); continue; }

            if (!store.get_doc(key.c_str()))
            {
                JsonNode *empty = JsonParser<>::parse("{}", 2);
                store.set_doc(key.c_str(), empty);
                if (journal_active)
                {
                    JournalEntry doc_ce{OpCode::SET, String<>(key.c_str()), String<>(), String<>("{}")};
                    journal.buffer().try_push(std::move(doc_ce));
                }
            }
            store.set(key.c_str(), path_str.c_str(), val);
            fprintf(stdout, "OK\n");

            if (journal_active)
            {
                JournalEntry e{OpCode::SET, String<>(key.c_str()), String<>(path_str.c_str()), String<>(val_start)};
                journal.buffer().try_push(std::move(e));
            }
            continue;
        }

        if (std::strncmp(p, "JSON.GET ", 9) == 0)
        {
            p = skip_spaces(p + 9);
            const char *key_start = p;
            while (*p && *p != ' ') p++;
            if (key_start == p) { fprintf(stdout, "ERR: missing key\n"); continue; }
            String<> key(key_start, static_cast<size_t>(p - key_start));

            p = skip_spaces(p);
            const char *path_str = p;

            fprintf(stdout, "%s\n", store.get(key.c_str(), *path_str ? path_str : nullptr).c_str());
            continue;
        }

        if (std::strncmp(p, "JSON.DEL ", 9) == 0)
        {
            p = skip_spaces(p + 9);
            const char *key_start = p;
            while (*p && *p != ' ') p++;
            if (key_start == p) { fprintf(stdout, "ERR: missing key\n"); continue; }
            String<> key(key_start, static_cast<size_t>(p - key_start));

            p = skip_spaces(p);
            if (*p == '\0') { fprintf(stdout, "ERR: missing path\n"); continue; }
            String<> del_path(p);

            bool ok = store.del(key.c_str(), del_path.c_str());
            fprintf(stdout, "%s\n", ok ? "OK" : "ERR");

            if (ok && journal_active)
            {
                JournalEntry e{OpCode::DEL, std::move(key), std::move(del_path), String<>()};
                journal.buffer().try_push(std::move(e));
            }
            continue;
        }

        if (std::strncmp(p, "JSON.TYPE ", 10) == 0)
        {
            p = skip_spaces(p + 10);
            const char *key_start = p;
            while (*p && *p != ' ') p++;
            if (key_start == p) { fprintf(stdout, "ERR: missing key\n"); continue; }
            String<> key(key_start, static_cast<size_t>(p - key_start));

            p = skip_spaces(p);
            const char *path_str = p;

            JsonNode *node = store.get_node(key.c_str(), *path_str ? path_str : nullptr);
            if (!node) { fprintf(stdout, "null\n"); continue; }
            switch (node->type)
            {
            case JsonType::Null:   fprintf(stdout, "null\n"); break;
            case JsonType::Bool:   fprintf(stdout, "boolean\n"); break;
            case JsonType::Number: fprintf(stdout, "number\n"); break;
            case JsonType::String: fprintf(stdout, "string\n"); break;
            case JsonType::Array:  fprintf(stdout, "array\n"); break;
            case JsonType::Object: fprintf(stdout, "object\n"); break;
            }
            continue;
        }

        fprintf(stdout, "ERR: unknown command '%s'\n", p);
    }
}

int main()
{
    run_repl();
    return 0;
}
