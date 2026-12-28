#include "device_names.h"

#include <algorithm>
#include <cstring>
#include <iterator>

namespace device_names
{
    namespace
    {
        // Length of the UTF-8 character at `text`, or 0 if it isn't valid
        size_t character_length(const char* text, size_t available)
        {
            const uint8_t first = (uint8_t)text[0];
            const size_t length = first < 0x80 ? 1 : first >= 0xC2 && first < 0xE0 ? 2 : first >= 0xE0 && first < 0xF0 ? 3
                                  : first >= 0xF0 && first < 0xF5 ? 4 : 0;
            if (length > available)
                return 0;
            for (size_t i = 1; i < length; i++)
                if (((uint8_t)text[i] & 0xC0) != 0x80)
                    return 0;
            return length;
        }

        // Safe to show and to put in a JSON string; fills the rest with 0
        void clean(const char* name, size_t size, char (&out)[sizeof(entry::name)])
        {
            memset(out, 0, sizeof(out));
            size_t used = 0;
            for (size_t i = 0; i < size && name[i] != '\0';)
            {
                const size_t length = character_length(name + i, size - i);
                if (length == 0 || (uint8_t)name[i] < ' ' || name[i] == 0x7F)
                {
                    i++;
                    continue;
                }
                if (used + length > sizeof(out) - 1)
                    break;
                memcpy(out + used, name + i, length);
                if (out[used] == '"')
                    out[used] = '\'';
                else if (out[used] == '\\')
                    out[used] = '/';
                used += length;
                i += length;
            }
        }

        bool is_valid(const entry& e)
        {
            char cleaned[sizeof(e.name)];
            clean(e.name, sizeof(e.name), cleaned);
            return e.used <= 1 && memcmp(cleaned, e.name, sizeof(cleaned)) == 0;
        }
    }

    bool list::load(const void* stored, size_t size)
    {
        const uint8_t* const from = static_cast<const uint8_t*>(stored);
        uint16_t version;
        if (size != sizeof(data) || (memcpy(&version, from, sizeof(version)), version != VERSION))
            return false;
        for (size_t i = 0; i < MAX_DEVICES; i++)
        {
            entry e;
            memcpy(&e, from + offsetof(data, entries) + i * sizeof(entry), sizeof(e));
            if (!is_valid(e))
                return false;
        }
        memcpy(&current_, stored, sizeof(current_));
        return true;
    }

    const char* list::find(const uint8_t* address) const
    {
        for (const entry& e : current_.entries)
            if (e.used && memcmp(e.address, address, sizeof(e.address)) == 0)
                return e.name;
        return nullptr;
    }

    bool list::learn(const uint8_t* address, const char* name, size_t size)
    {
        entry e = { };
        clean(name, size, e.name);
        const char* const known = find(address);
        if (e.name[0] == '\0' || (known != nullptr && strcmp(known, e.name) == 0))
            return false;
        e.used = 1;
        memcpy(e.address, address, sizeof(e.address));
        forget(address);
        std::move_backward(std::begin(current_.entries), std::end(current_.entries) - 1, std::end(current_.entries));
        current_.entries[0] = e;
        return true;
    }

    bool list::forget(const uint8_t* address)
    {
        for (entry& e : current_.entries)
        {
            if (!e.used || memcmp(e.address, address, sizeof(e.address)) != 0)
                continue;
            std::move(&e + 1, std::end(current_.entries), &e);
            current_.entries[MAX_DEVICES - 1] = { };
            return true;
        }
        return false;
    }

    void list::clear()
    {
        current_ = { VERSION, 0, { } };
    }
}
