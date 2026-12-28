// Host unit tests for the USB drive's contents (usb_drive.cpp), read back the way a computer does.
// Run with tests/run_tests.sh. With a file name and an output name, writes the drive as an image instead.

#include "usb_drive.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond) check((cond), #cond, __FILE__, __LINE__)

static void check(bool ok, const char* what, const char* file, int line)
{
    ++g_checks;
    if (!ok)
    {
        ++g_failures;
        std::printf("FAIL %s:%d: %s\n", file, line, what);
    }
}

using bytes = std::vector<uint8_t>;

static bytes make_image(const bytes& file)
{
    bytes image(usb_drive::NUM_SECTORS * usb_drive::SECTOR_SIZE, 0xEE);
    for (uint32_t i = 0; i < usb_drive::NUM_SECTORS; i++)
        usb_drive::read_sector(i, file.data(), file.size(), &image[i * usb_drive::SECTOR_SIZE]);
    return image;
}

static uint32_t get16(const uint8_t* p) { return p[0] | p[1] << 8; }
static uint32_t get32(const uint8_t* p) { return get16(p) | get16(p + 2) << 16; }

static void test_file(size_t size)
{
    bytes file(size);
    for (size_t i = 0; i < size; i++)
        file[i] = (uint8_t)(i * 31 + i / 512 + 1);
    const bytes image = make_image(file);

    // Everything is found through the boot sector
    const uint8_t* const boot = image.data();
    CHECK(boot[510] == 0x55 && boot[511] == 0xAA && get16(boot + 11) == 512 && boot[13] == 1);
    CHECK(get16(boot + 19) * 512 == image.size());
    const size_t fat_size = get16(boot + 22) * 512, fats = get16(boot + 14) * 512, root = fats + boot[16] * fat_size;
    const size_t root_entries = get16(boot + 17), data = root + root_entries * 32;
    CHECK((image.size() - data) / 512 < 4085); // Otherwise a computer would take it for FAT16
    CHECK(memcmp(&image[fats], &image[fats + fat_size], fat_size) == 0);
    CHECK(get16(&image[fats]) == 0xFFF8 && image[fats + 2] == 0xFF);

    std::string label, long_name;
    int files = 0;
    for (size_t i = 0; i < root_entries && image[root + i * 32] != 0; i++)
    {
        const uint8_t* const entry = &image[root + i * 32];
        if (entry[11] == 0x0F)
        {
            std::string part;
            for (const int at : { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 })
                if (get16(entry + at) != 0 && get16(entry + at) != 0xFFFF)
                    part += (char)get16(entry + at);
            long_name = part + long_name;
        }
        else if (entry[11] & 0x08)
        {
            label.assign(entry, entry + 11);
        }
        else
        {
            files++;
            CHECK(entry[11] & 0x01); // Read-only
            CHECK(get32(entry + 28) == size);
            uint8_t checksum = 0;
            for (int j = 0; j < 11; j++)
                checksum = (uint8_t)((checksum >> 1 | checksum << 7) + entry[j]);
            CHECK((entry - 32)[13] == checksum && (entry - 32)[0] % 32 == 1); // The long name belongs to it

            bytes found;
            uint32_t cluster = get16(entry + 26);
            CHECK((cluster == 0) == (size == 0));
            while (cluster >= 2 && cluster < 0xFF0 && found.size() <= size)
            {
                const uint8_t* const from = &image[data + (cluster - 2) * 512];
                found.insert(found.end(), from, from + 512);
                cluster = get16(&image[fats + cluster * 3 / 2]) >> (cluster % 2 * 4) & 0xFFF;
            }
            CHECK(size == 0 || cluster == 0xFFF);
            CHECK(found.size() == (size + 511) / 512 * 512);
            found.resize(size);
            CHECK(found == file);
        }
    }
    CHECK(files == 1);
    CHECK(label == "AUDIOSWITCH");
    CHECK(long_name == "audio-switch.html");
}

int main(int argc, char** argv)
{
    if (argc == 3)
    {
        std::ifstream in(argv[1], std::ios::binary);
        const bytes file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const bytes image = make_image(file);
        std::ofstream(argv[2], std::ios::binary).write((const char*)image.data(), (std::streamsize)image.size());
        return 0;
    }

    for (const size_t size : { (size_t)0, (size_t)1, (size_t)511, (size_t)512, (size_t)513, (size_t)33264, usb_drive::MAX_FILE_SIZE - 1, usb_drive::MAX_FILE_SIZE })
        test_file(size);

    std::printf("usb_drive: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
