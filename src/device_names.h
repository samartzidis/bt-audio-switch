#pragma once

#include <cstddef>
#include <cstdint>

/// @brief The Bluetooth names of paired devices, learned when they connect. Free of Pico SDK and BTstack code.
namespace device_names
{
    // Stored in flash as they are: only fixed-size members, no padding. Change VERSION with the layout
    constexpr uint16_t VERSION = 1;
    constexpr size_t MAX_DEVICES = 16; // As many as there can be pairings (NVM_NUM_LINK_KEYS)

    struct entry
    {
        uint8_t address[6];
        uint8_t used;
        uint8_t reserved;
        char name[32]; // UTF-8, without control characters, quotes and backslashes; ends with 0
    };

    struct data
    {
        uint16_t version;
        uint16_t reserved;
        entry entries[MAX_DEVICES]; // Latest first
    };
    static_assert(sizeof(data) == 4 + MAX_DEVICES * 40);

    class list
    {
    public:
        /// Use data read from flash. Returns false, changing nothing, if it isn't valid.
        bool load(const void* stored, size_t size);
        const data& current() const { return current_; }

        /// nullptr if not known
        const char* find(const uint8_t* address) const;

        /// Remember a name as the device sent it: any bytes, up to `size` or a 0. Too long names are shortened.
        /// Returns whether something changed.
        bool learn(const uint8_t* address, const char* name, size_t size);
        bool forget(const uint8_t* address);
        void clear();

    private:
        data current_ = { VERSION, 0, { } };
    };
}
