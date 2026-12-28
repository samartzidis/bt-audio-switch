// What the Pico is over USB: a serial port (the SDK's stdio: settings commands, debug console), the SDK's reset
// interface (for picotool), and a read-only drive with the settings page. Replaces the SDK's default descriptors.
// TinyUSB runs in one of core 0's low-priority interrupts, started by stdio_init_all().

#include <algorithm>
#include <cstring>
#include <iterator>

#include "hardware/regs/addressmap.h"
#include "pico/unique_id.h"
#include "pico/usb_reset.h"
#include "tusb.h"

#include "usb_drive.h"

extern "C" const uint8_t settings_page[];
extern "C" const uint8_t settings_page_end[];

namespace
{
    enum interface : uint8_t
    {
        ITF_SERIAL, // Two interfaces
        ITF_SERIAL_DATA,
        ITF_RESET,
        ITF_DRIVE,
        NUM_INTERFACES
    };
    static_assert(ITF_RESET == PICO_USB_RESET_MS_OS_20_DESCRIPTOR_ITF); // So Windows finds its driver

    enum string : uint8_t
    {
        STR_LANGUAGE,
        STR_MANUFACTURER,
        STR_PRODUCT,
        STR_SERIAL_NUMBER,
        STR_SERIAL,
        STR_RESET,
        STR_DRIVE,
    };

    constexpr uint8_t EP_SERIAL_NOTIFY = 0x81, EP_SERIAL_OUT = 0x02, EP_SERIAL_IN = 0x82, EP_DRIVE_OUT = 0x03, EP_DRIVE_IN = 0x83;

    // Vendor and product as in the SDK, so picotool still finds the board
    const tusb_desc_device_t DEVICE = {
        .bLength = sizeof(tusb_desc_device_t),
        .bDescriptorType = TUSB_DESC_DEVICE,
        .bcdUSB = 0x0210, // The reset interface's Microsoft descriptor needs 2.1
        .bDeviceClass = TUSB_CLASS_MISC,
        .bDeviceSubClass = MISC_SUBCLASS_COMMON,
        .bDeviceProtocol = MISC_PROTOCOL_IAD,
        .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
        .idVendor = 0x2E8A,
        .idProduct = 0x000A,
        .bcdDevice = 0x0101, // Change with the interfaces: Windows remembers them by this
        .iManufacturer = STR_MANUFACTURER,
        .iProduct = STR_PRODUCT,
        .iSerialNumber = STR_SERIAL_NUMBER,
        .bNumConfigurations = 1,
    };

    constexpr uint16_t CONFIGURATION_LENGTH = TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_RPI_RESET_DESC_LEN + TUD_MSC_DESC_LEN;
    const uint8_t CONFIGURATION[] = {
        TUD_CONFIG_DESCRIPTOR(1, NUM_INTERFACES, 0, CONFIGURATION_LENGTH, 0, 250),
        TUD_CDC_DESCRIPTOR(ITF_SERIAL, STR_SERIAL, EP_SERIAL_NOTIFY, 8, EP_SERIAL_OUT, EP_SERIAL_IN, 64),
        TUD_RPI_RESET_DESCRIPTOR(ITF_RESET, STR_RESET),
        TUD_MSC_DESCRIPTOR(ITF_DRIVE, STR_DRIVE, EP_DRIVE_OUT, EP_DRIVE_IN, 64),
    };
    static_assert(sizeof(CONFIGURATION) == CONFIGURATION_LENGTH);

    bool g_ejected = false; // Until the Pico restarts or is plugged in again
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Descriptors
//

extern "C" const uint8_t* tud_descriptor_device_cb()
{
    return reinterpret_cast<const uint8_t*>(&DEVICE);
}

extern "C" const uint8_t* tud_descriptor_configuration_cb(uint8_t index)
{
    return CONFIGURATION;
}

extern "C" const uint16_t* tud_descriptor_string_cb(uint8_t index, uint16_t language)
{
    static uint16_t result[32]; // Header, then the characters
    char serial_number[PICO_UNIQUE_BOARD_ID_SIZE_BYTES * 2 + 1];
    const char* text;
    switch (index)
    {
        case STR_LANGUAGE: text = ""; break; // A code, set below
        case STR_MANUFACTURER: text = "Raspberry Pi"; break;
        case STR_PRODUCT: text = USBD_PRODUCT; break;
        case STR_SERIAL_NUMBER:
            pico_get_unique_board_id_string(serial_number, sizeof(serial_number));
            text = serial_number;
            break;
        case STR_SERIAL: text = "Board CDC"; break;
        case STR_RESET: text = "Reset"; break;
        case STR_DRIVE: text = "Settings page"; break;
        default: return nullptr;
    }

    size_t length = 1;
    if (index == STR_LANGUAGE)
        result[1] = 0x0409; // English
    else
        for (length = 0; length < std::size(result) - 1 && text[length] != '\0'; length++)
            result[1 + length] = (uint8_t)text[length];
    result[0] = (uint16_t)(TUSB_DESC_STRING << 8 | (2 * length + 2));
    return result;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Drive
//

extern "C" void tud_mount_cb()
{
    g_ejected = false;
}

extern "C" void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor[8], uint8_t product[16], uint8_t revision[4])
{
    memcpy(vendor, "Audio   ", 8);
    memcpy(product, "Switch          ", 16);
    memcpy(revision, "1.0 ", 4);
}

extern "C" bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
    if (g_ejected)
        tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00); // No medium
    return !g_ejected;
}

extern "C" void tud_msc_capacity_cb(uint8_t lun, uint32_t* block_count, uint16_t* block_size)
{
    *block_count = usb_drive::NUM_SECTORS;
    *block_size = usb_drive::SECTOR_SIZE;
}

extern "C" bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition, bool start, bool load_eject)
{
    if (load_eject)
        g_ejected = !start;
    return true;
}

extern "C" int32_t tud_msc_read10_cb(uint8_t lun, uint32_t sector, uint32_t offset, void* buffer, uint32_t size)
{
    static_assert(CFG_TUD_MSC_EP_BUFSIZE == usb_drive::SECTOR_SIZE); // One whole sector per call
    if (g_ejected || sector >= usb_drive::NUM_SECTORS || offset != 0 || size < usb_drive::SECTOR_SIZE)
        return -1;

    // Past the flash cache, which core 1 needs for the audio
    const uint8_t* const page = settings_page - XIP_BASE + XIP_NOCACHE_NOALLOC_BASE;
    usb_drive::read_sector(sector, page, (size_t)(settings_page_end - settings_page), static_cast<uint8_t*>(buffer));
    return usb_drive::SECTOR_SIZE;
}

extern "C" bool tud_msc_is_writable_cb(uint8_t lun)
{
    return false;
}

extern "C" int32_t tud_msc_write10_cb(uint8_t lun, uint32_t sector, uint32_t offset, uint8_t* buffer, uint32_t size)
{
    return -1;
}

extern "C" int32_t tud_msc_scsi_cb(uint8_t lun, const uint8_t command[16], void* buffer, uint16_t size)
{
    tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00); // Not supported
    return -1;
}
