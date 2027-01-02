// What the Pico is over USB: a serial port (the SDK's stdio: settings commands, debug console), the SDK's reset
// interface (for picotool), a read-only drive with the settings page, and a speaker. Replaces the SDK's default descriptors.
// TinyUSB runs in one of core 0's low-priority interrupts, started by stdio_init_all().

#include <algorithm>
#include <cstring>
#include <iterator>

#include "hardware/regs/addressmap.h"
#include "hardware/structs/usb.h"
#include "hardware/structs/usb_dpram.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "pico/time.h"
#include "pico/unique_id.h"
#include "pico/usb_reset.h"
#include "tusb.h"

#include "audio/dsp.h"
#include "usb.h"
#include "usb_audio.h"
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
        ITF_AUDIO, // Two interfaces
        ITF_AUDIO_STREAM,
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
        STR_AUDIO,
    };

    constexpr uint8_t EP_SERIAL_NOTIFY = 0x81, EP_SERIAL_OUT = 0x02, EP_SERIAL_IN = 0x82, EP_DRIVE_OUT = 0x03, EP_DRIVE_IN = 0x83;
    constexpr uint8_t EP_AUDIO_OUT = 0x04, EP_AUDIO_FEEDBACK = 0x84;

    // Vendor and product as in the SDK, so picotool still finds the board
    tusb_desc_device_t g_device = {
        .bLength = sizeof(tusb_desc_device_t),
        .bDescriptorType = TUSB_DESC_DEVICE,
        .bcdUSB = 0x0210, // The reset interface's Microsoft descriptor needs 2.1
        .bDeviceClass = TUSB_CLASS_MISC,
        .bDeviceSubClass = MISC_SUBCLASS_COMMON,
        .bDeviceProtocol = MISC_PROTOCOL_IAD,
        .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
        .idVendor = 0x2E8A,
        .idProduct = 0x000A,
        .bcdDevice = 0x0103, // Change with the interfaces: Windows remembers them by this. Another one without the speaker
        .iManufacturer = STR_MANUFACTURER,
        .iProduct = STR_PRODUCT,
        .iSerialNumber = STR_SERIAL_NUMBER,
        .bNumConfigurations = 1,
    };

    // The speaker (USB Audio Class 2, which Windows 10 and later, macOS and Linux have drivers for): the computer's stream
    // -> volume and mute -> speaker. Stereo, 16 or 24 bit, with a feedback endpoint that tells the computer how much to send
    constexpr uint32_t SAMPLE_RATES[] = { 44100, 48000 };
    enum audio_entity : uint8_t
    {
        AUDIO_STREAM = 1,
        AUDIO_VOLUME,
        AUDIO_SPEAKER,
        AUDIO_CLOCK,
    };
    constexpr uint16_t AUDIO_ENTITIES_LENGTH = TUD_AUDIO_DESC_CLK_SRC_LEN + TUD_AUDIO_DESC_INPUT_TERM_LEN +
        TUD_AUDIO_DESC_OUTPUT_TERM_LEN + TUD_AUDIO_DESC_FEATURE_UNIT_TWO_CHANNEL_LEN;
    constexpr uint16_t AUDIO_LENGTH = TUD_AUDIO_DESC_IAD_LEN + TUD_AUDIO_DESC_STD_AC_LEN + TUD_AUDIO_DESC_CS_AC_LEN +
        AUDIO_ENTITIES_LENGTH + TUD_AUDIO_DESC_STD_AS_INT_LEN +
        2 * (TUD_AUDIO_DESC_STD_AS_INT_LEN + TUD_AUDIO_DESC_CS_AS_INT_LEN + TUD_AUDIO_DESC_TYPE_I_FORMAT_LEN +
             TUD_AUDIO_DESC_STD_AS_ISO_EP_LEN + TUD_AUDIO_DESC_CS_AS_ISO_EP_LEN + TUD_AUDIO_DESC_STD_AS_ISO_FB_EP_LEN);
    static_assert(AUDIO_LENGTH == CFG_TUD_AUDIO_FUNC_1_DESC_LEN);
    constexpr uint32_t AUDIO_VOLUME_CONTROLS = (AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_MUTE_POS) | (AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_VOLUME_POS);
    constexpr uint32_t STEREO = AUDIO_CHANNEL_CONFIG_FRONT_LEFT | AUDIO_CHANNEL_CONFIG_FRONT_RIGHT;

    constexpr uint16_t MAX_FRAMES = 49; // One more than in 1 ms at 48 kHz
    static_assert(MAX_FRAMES * 2 * 3 == CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX);

    // One way to send the audio. The computer chooses one by its number when it starts to play; 0 is for not playing
    #define AUDIO_FORMAT_DESCRIPTOR(_setting, _bytes) \
        TUD_AUDIO_DESC_STD_AS_INT(ITF_AUDIO_STREAM, _setting, 2, 0), \
        TUD_AUDIO_DESC_CS_AS_INT(AUDIO_STREAM, AUDIO_CTRL_NONE, AUDIO_FORMAT_TYPE_I, AUDIO_DATA_FORMAT_TYPE_I_PCM, 2, STEREO, 0), \
        TUD_AUDIO_DESC_TYPE_I_FORMAT(_bytes, _bytes * 8), \
        TUD_AUDIO_DESC_STD_AS_ISO_EP(EP_AUDIO_OUT, (uint8_t)((uint8_t)TUSB_XFER_ISOCHRONOUS | (uint8_t)TUSB_ISO_EP_ATT_ASYNCHRONOUS | (uint8_t)TUSB_ISO_EP_ATT_DATA), MAX_FRAMES * 2 * _bytes, 1), \
        TUD_AUDIO_DESC_CS_AS_ISO_EP(AUDIO_CS_AS_ISO_DATA_EP_ATT_NON_MAX_PACKETS_OK, AUDIO_CTRL_NONE, AUDIO_CS_AS_ISO_DATA_EP_LOCK_DELAY_UNIT_MILLISEC, 1), \
        TUD_AUDIO_DESC_STD_AS_ISO_FB_EP(EP_AUDIO_FEEDBACK, 4, 1)
    constexpr uint8_t SETTING_16_BIT = 1, SETTING_24_BIT = 2;

    constexpr uint16_t CONFIGURATION_LENGTH = TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_RPI_RESET_DESC_LEN + TUD_MSC_DESC_LEN + AUDIO_LENGTH;
    #define COMMON_DESCRIPTORS \
        TUD_CDC_DESCRIPTOR(ITF_SERIAL, STR_SERIAL, EP_SERIAL_NOTIFY, 8, EP_SERIAL_OUT, EP_SERIAL_IN, 64), \
        TUD_RPI_RESET_DESCRIPTOR(ITF_RESET, STR_RESET), \
        TUD_MSC_DESCRIPTOR(ITF_DRIVE, STR_DRIVE, EP_DRIVE_OUT, EP_DRIVE_IN, 64)
    const uint8_t CONFIGURATION_WITHOUT_SPEAKER[] = {
        TUD_CONFIG_DESCRIPTOR(1, ITF_AUDIO, 0, CONFIGURATION_LENGTH - AUDIO_LENGTH, 0, 250), // The speaker's interfaces are the last
        COMMON_DESCRIPTORS,
    };
    static_assert(sizeof(CONFIGURATION_WITHOUT_SPEAKER) == CONFIGURATION_LENGTH - AUDIO_LENGTH);
    const uint8_t CONFIGURATION[] = {
        TUD_CONFIG_DESCRIPTOR(1, NUM_INTERFACES, 0, CONFIGURATION_LENGTH, 0, 250),
        COMMON_DESCRIPTORS,
        TUD_AUDIO_DESC_IAD(ITF_AUDIO, 2, 0),
        TUD_AUDIO_DESC_STD_AC(ITF_AUDIO, 0, STR_AUDIO),
        TUD_AUDIO_DESC_CS_AC(0x0200, AUDIO_FUNC_DESKTOP_SPEAKER, AUDIO_ENTITIES_LENGTH, 0),
        TUD_AUDIO_DESC_CLK_SRC(AUDIO_CLOCK, AUDIO_CLOCK_SOURCE_ATT_INT_PRO_CLK, AUDIO_CTRL_RW << AUDIO_CLOCK_SOURCE_CTRL_CLK_FRQ_POS, AUDIO_STREAM, 0),
        TUD_AUDIO_DESC_INPUT_TERM(AUDIO_STREAM, AUDIO_TERM_TYPE_USB_STREAMING, 0, AUDIO_CLOCK, 2, STEREO, 0, 0, 0),
        TUD_AUDIO_DESC_OUTPUT_TERM(AUDIO_SPEAKER, AUDIO_TERM_TYPE_OUT_GENERIC_SPEAKER, AUDIO_STREAM, AUDIO_VOLUME, AUDIO_CLOCK, 0, 0),
        TUD_AUDIO_DESC_FEATURE_UNIT_TWO_CHANNEL(AUDIO_VOLUME, AUDIO_STREAM, AUDIO_VOLUME_CONTROLS, 0u, 0u, 0), // Both channels together
        TUD_AUDIO_DESC_STD_AS_INT(ITF_AUDIO_STREAM, 0, 0, 0), // While nothing plays
        AUDIO_FORMAT_DESCRIPTOR(SETTING_16_BIT, 2),
        AUDIO_FORMAT_DESCRIPTOR(SETTING_24_BIT, 3),
    };
    static_assert(sizeof(CONFIGURATION) == CONFIGURATION_LENGTH);

    bool g_ejected = false; // Until the Pico restarts or is plugged in again

    bool g_has_speaker = true; // What the computer sees, or will when it is connected again
    enum { connected, disconnecting, disconnected } g_connection = connected;
    uint32_t g_connection_ms = 0; // Since when
    constexpr uint32_t REPLY_MS = 300;         // For the reply to the command that changed it
    constexpr uint32_t DISCONNECTED_MS = 1000; // So that the computer notices
    constexpr uint32_t START_MS = 3000;        // At most, to find out about the speaker: without USB the Pico can't be updated

    void set_speaker(bool on)
    {
        g_has_speaker = on;
        g_device.bcdDevice = on ? 0x0103 : 0x0113;
    }

    // False if it can't be done right now. A packet that is on its way still arrives after tud_disconnect(). Then the lines
    // go low, which the RP2040 driver takes for a bus reset: it forgets its endpoints. TinyUSB (0.18) would only handle the
    // packet after that, and crash when it makes the forgotten endpoint wait for the next one. So nothing may be left to handle
    bool disconnect()
    {
        constexpr uint32_t LAST_PACKET_US = 1000; // At most. Without a computer there may be no reset
        constexpr uint32_t CONTROL_ENDPOINT = USB_BUFF_STATUS_EP0_IN_BITS | USB_BUFF_STATUS_EP0_OUT_BITS; // Never forgotten

        const uint32_t interrupts = save_and_disable_interrupts();
        const bool idle = !tud_task_event_ready() && usb_hw->buf_status == 0;
        if (idle)
        {
            tud_disconnect();
            const uint32_t start_us = time_us_32();
            while (!(usb_hw->sie_status & USB_SIE_STATUS_BUS_RESET_BITS) && time_us_32() - start_us < LAST_PACKET_US)
                tight_loop_contents();
            hw_clear_bits(&usb_hw->buf_status, ~CONTROL_ENDPOINT);
        }
        restore_interrupts(interrupts);
        return idle;
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Connection
//

void usb::wait_for_speaker()
{
    tud_disconnect(); // So soon after starting that the computer hasn't noticed the Pico yet
    g_connection = disconnected;
    g_connection_ms = to_ms_since_boot(get_absolute_time());
}

void usb::task(speaker wanted, uint32_t now_ms)
{
    static bool started = false; // Connected for the first time
    const uint32_t elapsed = now_ms - g_connection_ms;
    switch (g_connection)
    {
        case connected:
            started = true;
            if (wanted == speaker::unknown || (wanted == speaker::on) == g_has_speaker)
                return;
            g_connection = disconnecting;
            break;
        case disconnecting:
            if (elapsed < REPLY_MS || !disconnect())
                return;
            usb_audio::input.close();
            g_connection = disconnected;
            break;
        case disconnected:
            if (started ? elapsed < DISCONNECTED_MS : wanted == speaker::unknown && elapsed < START_MS)
                return;
            set_speaker(wanted != speaker::off);
            tud_connect();
            g_connection = connected;
            break;
    }
    g_connection_ms = now_ms;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Descriptors
//

extern "C" const uint8_t* tud_descriptor_device_cb()
{
    return reinterpret_cast<const uint8_t*>(&g_device);
}

extern "C" const uint8_t* tud_descriptor_configuration_cb(uint8_t index)
{
    return g_has_speaker ? CONFIGURATION : CONFIGURATION_WITHOUT_SPEAKER;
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
        case STR_AUDIO: text = USBD_PRODUCT " (USB)"; break; // Another name than over Bluetooth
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

extern "C" void tud_umount_cb()
{
    usb_audio::input.close();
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

////////////////////////////////////////////////////////////////////////////////////////////////////
// Speaker: passes everything on to usb_audio, which core 1 plays from
//

extern "C" bool tud_audio_set_itf_cb(uint8_t rhport, const tusb_control_request_t* request)
{
    if (tu_u16_low(request->wIndex) != ITF_AUDIO_STREAM)
        return true;
    if (const uint8_t setting = tu_u16_low(request->wValue); setting != 0)
    {
        usb_audio::input.open(setting == SETTING_24_BIT ? 24 : 16);
        tud_audio_fb_set(usb_audio::input.feedback()); // Also starts sending it
    }
    else
    {
        usb_audio::input.close();
    }
    return true;
}

// Before a stream is closed, or opened again. TinyUSB (0.18) leaves the endpoints waiting for a packet, and its RP2040
// driver panics when the next stream makes them wait again. Opening enables them again
extern "C" bool tud_audio_set_itf_close_EP_cb(uint8_t rhport, const tusb_control_request_t* request)
{
    constexpr uint8_t OUT = EP_AUDIO_OUT, FEEDBACK = EP_AUDIO_FEEDBACK & 0x0F;
    usb_dpram->ep_ctrl[OUT - 1].out = 0; // Starts at endpoint 1
    usb_dpram->ep_ctrl[FEEDBACK - 1].in = 0;
    usb_dpram->ep_buf_ctrl[OUT].out = 0;
    usb_dpram->ep_buf_ctrl[FEEDBACK].in = 0;
    return true;
}

// The next packet can only come once this task has run again, and it has to within 1 ms: nothing slow here
extern "C" bool tud_audio_rx_done_post_read_cb(uint8_t rhport, uint16_t size, uint8_t function, uint8_t endpoint, uint8_t setting)
{
    alignas(int16_t) static uint8_t packet[CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX];
    static int32_t samples[MAX_FRAMES * 2];
    const size_t length = tud_audio_read(packet, sizeof(packet));
    const size_t num_frames = std::min<size_t>(length / (setting == SETTING_24_BIT ? 6 : 4), MAX_FRAMES);
    if (setting == SETTING_24_BIT)
        dsp::from_24_bit(packet, samples, num_frames * 2);
    else
        dsp::from_16_bit(reinterpret_cast<const int16_t*>(packet), samples, num_frames * 2);
    usb_audio::input.receive(samples, num_frames, to_ms_since_boot(get_absolute_time()), usb_hw->sof_rd);
    tud_audio_fb_set(usb_audio::input.feedback());
    return true;
}

extern "C" bool tud_audio_get_req_entity_cb(uint8_t rhport, const tusb_control_request_t* control_request)
{
    const audio_control_request_t* const request = reinterpret_cast<const audio_control_request_t*>(control_request);
    const auto reply = [&](auto data) { return tud_audio_buffer_and_schedule_control_xfer(rhport, control_request, &data, sizeof(data)); };
    const bool current = request->bRequest == AUDIO_CS_REQ_CUR, range = request->bRequest == AUDIO_CS_REQ_RANGE;

    if (request->bEntityID == AUDIO_CLOCK)
    {
        if (request->bControlSelector == AUDIO_CS_CTRL_SAM_FREQ && current)
            return reply(audio_control_cur_4_t{ (int32_t)usb_audio::input.sample_rate() });
        if (request->bControlSelector == AUDIO_CS_CTRL_CLK_VALID && current)
            return reply(audio_control_cur_1_t{ 1 });
        if (request->bControlSelector == AUDIO_CS_CTRL_SAM_FREQ && range)
        {
            audio_control_range_4_n_t(std::size(SAMPLE_RATES)) rates = { };
            rates.wNumSubRanges = std::size(SAMPLE_RATES);
            for (size_t i = 0; i < std::size(SAMPLE_RATES); i++)
                rates.subrange[i].bMin = rates.subrange[i].bMax = (int32_t)SAMPLE_RATES[i];
            return reply(rates);
        }
    }
    else if (request->bEntityID == AUDIO_VOLUME)
    {
        if (request->bControlSelector == AUDIO_FU_CTRL_MUTE && current)
            return reply(audio_control_cur_1_t{ usb_audio::input.is_muted() });
        if (request->bControlSelector == AUDIO_FU_CTRL_VOLUME && current)
            return reply(audio_control_cur_2_t{ usb_audio::input.usb_volume() });
        if (request->bControlSelector == AUDIO_FU_CTRL_VOLUME && range)
        {
            audio_control_range_2_n_t(1) volumes = { };
            volumes.wNumSubRanges = 1;
            volumes.subrange[0].bMin = usb_audio::MIN_VOLUME;
            volumes.subrange[0].bMax = usb_audio::MAX_VOLUME;
            volumes.subrange[0].bRes = usb_audio::VOLUME_STEP;
            return reply(volumes);
        }
    }
    return false;
}

extern "C" bool tud_audio_set_req_entity_cb(uint8_t rhport, const tusb_control_request_t* control_request, uint8_t* data)
{
    const audio_control_request_t* const request = reinterpret_cast<const audio_control_request_t*>(control_request);
    if (request->bRequest != AUDIO_CS_REQ_CUR)
        return false;

    if (request->bEntityID == AUDIO_CLOCK && request->bControlSelector == AUDIO_CS_CTRL_SAM_FREQ && request->wLength == 4)
    {
        const uint32_t sample_rate = tu_unaligned_read32(data);
        if (std::find(std::begin(SAMPLE_RATES), std::end(SAMPLE_RATES), sample_rate) == std::end(SAMPLE_RATES))
            return false;
        usb_audio::input.set_sample_rate(sample_rate);
        return true;
    }
    if (request->bEntityID == AUDIO_VOLUME && request->bControlSelector == AUDIO_FU_CTRL_MUTE && request->wLength == 1)
    {
        usb_audio::input.set_mute(data[0] != 0);
        return true;
    }
    if (request->bEntityID == AUDIO_VOLUME && request->bControlSelector == AUDIO_FU_CTRL_VOLUME && request->wLength == 2)
    {
        const int16_t volume = (int16_t)tu_unaligned_read16(data);
        usb_audio::input.set_volume(std::clamp(volume, usb_audio::MIN_VOLUME, usb_audio::MAX_VOLUME));
        return true;
    }
    return false;
}
