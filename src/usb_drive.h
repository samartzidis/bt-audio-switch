#pragma once

#include <cstddef>
#include <cstdint>

/// @brief The contents of the small read-only drive that the Pico shows over USB: a FAT12 volume with one file, the
/// settings page. Nothing is stored as an image; each sector is made when it is read. Free of Pico SDK code.
namespace usb_drive
{
    constexpr size_t SECTOR_SIZE = 512;
    constexpr uint32_t NUM_SECTORS = 256; // 128 KB

    /// Largest file that fits
    constexpr size_t MAX_FILE_SIZE = (NUM_SECTORS - 7) * SECTOR_SIZE;

    /// @param sector Must be below NUM_SECTORS
    /// @param file Contents of the file, at most MAX_FILE_SIZE bytes
    /// @param out SECTOR_SIZE bytes
    void read_sector(uint32_t sector, const uint8_t* file, size_t file_size, uint8_t* out);
}
