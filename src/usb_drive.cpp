#include "usb_drive.h"

#include <algorithm>
#include <cstring>

namespace usb_drive
{
    namespace
    {
        // Layout: boot sector, two copies of the file allocation table, root directory, then the file, in one piece
        // from cluster 2 on. A cluster is one sector.
        constexpr uint32_t NUM_FATS = 2;
        constexpr uint32_t ROOT_SECTORS = 4;
        constexpr uint32_t FAT_START = 1;
        constexpr uint32_t ROOT_START = FAT_START + NUM_FATS;
        constexpr uint32_t DATA_START = ROOT_START + ROOT_SECTORS;
        constexpr uint32_t FIRST_CLUSTER = 2;
        constexpr uint32_t NUM_CLUSTERS = NUM_SECTORS - DATA_START;
        static_assert(MAX_FILE_SIZE == NUM_CLUSTERS * SECTOR_SIZE);
        static_assert((NUM_CLUSTERS + FIRST_CLUSTER) * 3 / 2 < SECTOR_SIZE); // The table fits in one sector

        constexpr char LABEL[] = "AUDIOSWITCH";          // 11 characters
        constexpr char SHORT_NAME[] = "AUDIO-~1HTM";     // 8 + 3
        constexpr char LONG_NAME[] = "audio-switch.html";
        constexpr uint16_t DATE = (2026 - 1980) << 9 | 1 << 5 | 1; // Always the same: the Pico has no clock

        constexpr size_t ENTRY_SIZE = 32;
        constexpr uint8_t READ_ONLY = 0x01, VOLUME_LABEL = 0x08, LONG_NAME_PART = 0x0F;

        void put16(uint8_t* out, uint32_t value)
        {
            out[0] = (uint8_t)value;
            out[1] = (uint8_t)(value >> 8);
        }

        void put32(uint8_t* out, uint32_t value)
        {
            put16(out, value);
            put16(out + 2, value >> 16);
        }

        void boot_sector(uint8_t* out)
        {
            const uint8_t jump[] = { 0xEB, 0x3C, 0x90 };
            memcpy(out, jump, sizeof(jump));
            memcpy(out + 3, "MSDOS5.0", 8);
            put16(out + 11, SECTOR_SIZE);
            out[13] = 1; // Sectors per cluster
            put16(out + 14, FAT_START);
            out[16] = NUM_FATS;
            put16(out + 17, ROOT_SECTORS * SECTOR_SIZE / ENTRY_SIZE);
            put16(out + 19, NUM_SECTORS);
            out[21] = 0xF8;       // Not a floppy disk
            put16(out + 22, 1);   // Sectors per table
            put16(out + 24, 1);   // Geometry: not used
            put16(out + 26, 1);
            out[36] = 0x80;       // Drive number
            out[38] = 0x29;       // The next three fields are present
            put32(out + 39, 0x41535731); // Serial number
            memcpy(out + 43, LABEL, 11);
            memcpy(out + 54, "FAT12   ", 8);
            out[510] = 0x55;
            out[511] = 0xAA;
        }

        // 12 bits per cluster: the number of the file's next cluster
        void allocation_table(size_t file_size, uint8_t* out)
        {
            const auto set = [out](uint32_t cluster, uint32_t value) {
                uint8_t* const at = out + cluster * 3 / 2;
                const uint32_t shift = cluster % 2 * 4;
                const uint32_t old = at[0] | at[1] << 8;
                put16(at, (old & ~(0xFFFu << shift)) | value << shift);
            };
            set(0, 0xFF8);
            set(1, 0xFFF);
            const uint32_t clusters = (uint32_t)((file_size + SECTOR_SIZE - 1) / SECTOR_SIZE);
            for (uint32_t i = 0; i < clusters; i++)
                set(FIRST_CLUSTER + i, i + 1 == clusters ? 0xFFF : FIRST_CLUSTER + i + 1);
        }

        void root_directory(size_t file_size, uint8_t* out)
        {
            memcpy(out, LABEL, 11);
            out[11] = VOLUME_LABEL;
            put16(out + 24, DATE);
            out += ENTRY_SIZE;

            // The long name comes before the short one, last part first, 13 characters per entry
            uint8_t checksum = 0;
            for (size_t i = 0; i < 11; i++)
                checksum = (uint8_t)((checksum >> 1 | checksum << 7) + SHORT_NAME[i]);
            constexpr size_t LENGTH = sizeof(LONG_NAME) - 1;
            constexpr size_t PARTS = (LENGTH + 12) / 13;
            static_assert((PARTS + 2) * ENTRY_SIZE <= SECTOR_SIZE);
            for (size_t part = PARTS; part > 0; part--)
            {
                out[0] = (uint8_t)(part | (part == PARTS ? 0x40 : 0));
                out[11] = LONG_NAME_PART;
                out[13] = checksum;
                for (size_t i = 0; i < 13; i++)
                {
                    const size_t from = (part - 1) * 13 + i;
                    const size_t to = i < 5 ? 1 + i * 2 : i < 11 ? 14 + (i - 5) * 2 : 28 + (i - 11) * 2;
                    put16(out + to, from < LENGTH ? (uint8_t)LONG_NAME[from] : from == LENGTH ? 0 : 0xFFFF);
                }
                out += ENTRY_SIZE;
            }

            memcpy(out, SHORT_NAME, 11);
            out[11] = READ_ONLY;
            put16(out + 16, DATE); // Created
            put16(out + 18, DATE); // Opened
            put16(out + 24, DATE); // Changed
            put16(out + 26, file_size > 0 ? FIRST_CLUSTER : 0);
            put32(out + 28, (uint32_t)file_size);
        }
    }

    void read_sector(uint32_t sector, const uint8_t* file, size_t file_size, uint8_t* out)
    {
        memset(out, 0, SECTOR_SIZE);
        if (sector < FAT_START)
            boot_sector(out);
        else if (sector < ROOT_START)
            allocation_table(file_size, out);
        else if (sector == ROOT_START)
            root_directory(file_size, out);
        else if (sector >= DATA_START)
        {
            const size_t offset = (sector - DATA_START) * SECTOR_SIZE;
            if (offset < file_size)
                memcpy(out, file + offset, std::min(SECTOR_SIZE, file_size - offset));
        }
    }
}
