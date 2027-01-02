/*
 * Bluetooth A2DP sink for audio-switch.
 *
 * The A2DP/AVRCP setup and the SBC buffering and decoding below are adapted from BTstack's
 * example/a2dp_sink_demo.c, which carries this notice:
 *
 * Copyright (C) 2023 BlueKitchen GmbH
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the copyright holders nor the names of
 *    contributors may be used to endorse or promote products derived
 *    from this software without specific prior written permission.
 * 4. Any redistribution, use, or modification is done solely for
 *    personal benefit and not for any commercial purpose or for
 *    monetary gain.
 *
 * THIS SOFTWARE IS PROVIDED BY BLUEKITCHEN GMBH AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 * FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL BLUEKITCHEN
 * GMBH OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
 * OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
 * AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF
 * THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 * BTstack itself is used under the Raspberry Pi licence in the Pico SDK
 * (src/rp2_common/pico_btstack/LICENSE.RP), which covers its use on the Pico W.
 */

#include "bt.h"

#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "pico/util/queue.h"
#include "btstack.h"
#include "btstack_resample.h"
#include "btstack_ring_buffer.h"
#include "btstack_tlv.h"
#include "classic/btstack_sbc_bluedroid.h"
#include "hci_dump.h"
#include "hci_dump_embedded_stdout.h"

#include "audio/audio_out.h"
#include "board.h"
#include "bootsel_button.h"
#include "cpu_load.h"
#include "device_names.h"
#include "globals.h"
#include "logger.h"
#include "settings.h"
#include "usb_audio.h"

namespace bt
{
    namespace
    {
        ////////////////////////////////////////////////////////////////////////////////////////////
        // Definitions
        //

        constexpr uint32_t EVENT_QUEUE_LEN = 16;
        constexpr uint32_t REQUEST_QUEUE_LEN = 4;
        constexpr uint32_t REQUEST_POLL_MS = 20;
        constexpr uint32_t SIGNAL_RECENT_MS = 100; // Audio heard within this long counts as playing now

        // Class of Device: service classes Audio + Rendering, major class Audio/Video, minor class Loudspeaker
        constexpr uint32_t CLASS_OF_DEVICE = 0x240414;

        enum class request_type : uint8_t { disconnect, forget_pairings, status, pairing_window, next_preset };

        constexpr int NUM_CHANNELS = 2;
        constexpr int BYTES_PER_FRAME = 2 * NUM_CHANNELS;
        constexpr int MAX_SBC_FRAME_SIZE = 120;
        constexpr int SBC_MAX_AUDIO_FRAMES_PER_BLOCK = 128;
        constexpr int RESAMPLE_ADDITIONAL_FRAMES = 16;
        constexpr int RESAMPLE_OUTPUT_FRAMES = SBC_MAX_AUDIO_FRAMES_PER_BLOCK + RESAMPLE_ADDITIONAL_FRAMES;

        // SBC frames buffered before playback starts, and the fill level kept by resampling:
        // below OPTIMAL_FRAMES_MIN stretch the audio slightly, above OPTIMAL_FRAMES_MAX compress it
        constexpr int OPTIMAL_FRAMES_MIN = 60;
        constexpr int OPTIMAL_FRAMES_MAX = 80;
        constexpr int ADDITIONAL_FRAMES = 30;

        // Playback latency reported to the source (AVDTP delay reporting, in 100 us units): the SBC buffer at its
        // middle fill level plus audio_out's 4 x 256 frames, at 44.1 kHz: about 225 ms. BTstack advertises delay
        // reporting, and a source that enables it (Windows does) expects an initial report once the stream is
        // configured: Windows tears the connection down without one.
        constexpr uint16_t DELAY_REPORT_100US =
            (uint16_t)((((OPTIMAL_FRAMES_MIN + OPTIMAL_FRAMES_MAX) / 2) * SBC_MAX_AUDIO_FRAMES_PER_BLOCK + 4 * 256) *
                       10000ull / 44100);
        constexpr uint32_t DELAY_REPORT_RETRY_MS = 2;
        constexpr int DELAY_REPORT_MAX_TRIES = 50;

        // Preferred device (see board.h): its address in BTstack's key-value store in flash, next to the pairings
        constexpr uint32_t PREFERRED_TAG = ('A' << 24) | ('S' << 16) | ('P' << 8) | 'R';
        constexpr uint32_t SETTINGS_TAG = ((uint32_t)'A' << 24) | ('S' << 16) | ('E' << 8) | 'T'; // Sound settings, stored likewise
        constexpr uint32_t RECONNECT_FIRST_DELAY_MS = 2000;   // First try after the stack is up
        constexpr uint32_t NAMES_TAG = ((uint32_t)'A' << 24) | ('N' << 16) | ('A' << 8) | 'M'; // Names of paired devices, likewise
        constexpr uint32_t LOCAL_NAME_TAG = ((uint32_t)'A' << 24) | ('L' << 16) | ('N' << 8) | 'M'; // Our own name, if changed
        constexpr uint32_t NO_SPEAKER_TAG = ((uint32_t)'A' << 24) | ('U' << 16) | ('S' << 8) | 'B'; // Only there when the USB speaker is switched off
        constexpr uint32_t LOUDNESS_TAG = ((uint32_t)'A' << 24) | ('L' << 16) | ('D' << 8) | 'N'; // How much sources are turned down
        constexpr uint32_t WIDTHS_TAG = ((uint32_t)'A' << 24) | ('W' << 16) | ('I' << 8) | 'D'; // How wide the presets sound
        constexpr uint32_t NAME_REQUEST_DELAY_MS = 3000;      // After a source connected, when the connection has settled
        // How long a device may take to answer when we connect to it, in units of 0.625 ms: 5.12 s, the Bluetooth default.
        // BTstack's is 15 s, and a device asked for on the settings page may have to wait for the preferred one's attempt
        constexpr uint16_t PAGE_TIMEOUT = 0x2000;
        constexpr uint32_t AVRCP_CONNECT_DELAY_MS = 1500;     // After we connected A2DP: AVRCP, unless the source did
        constexpr uint32_t VOLUME_WAIT_MS = 2000;             // Streaming with AVRCP up this long without a volume: full scale
        constexpr uint32_t VOLUME_WAIT_NO_AVRCP_MS = 10000;   // The same when the source doesn't connect AVRCP

        // We support all SBC configurations with bitpool 2-53
        uint8_t media_sbc_codec_capabilities[] = {
            0xFF, // all sampling frequencies and channel modes
            0xFF, // all block lengths, subbands and allocation methods
            2, 53
        };

        struct sbc_configuration_t
        {
            uint8_t reconfigure;
            uint8_t num_channels;
            uint16_t sampling_frequency;
            uint8_t block_length;
            uint8_t subbands;
            uint8_t min_bitpool_value;
            uint8_t max_bitpool_value;
            btstack_sbc_channel_mode_t channel_mode;
            btstack_sbc_allocation_method_t allocation_method;
        };

        struct a2dp_connection_t
        {
            bd_addr_t addr;
            hci_con_handle_t con_handle;
            uint16_t a2dp_cid;
            uint8_t a2dp_local_seid;
            bool streaming;
            bool outgoing;                 // We connected it (preferred device reconnect)
            bool we_configure;             // We query the source's endpoints and configure the stream (see delay report)
            bool delay_report_after_open;  // Send the delay report once the stream is established
            sbc_configuration_t sbc_configuration;
        };

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Global variables
        //

        // Cross-core queues
        queue_t g_events;   // core 1 -> core 0
        queue_t g_requests; // core 0 -> core 1

        // Everything below is core 1 only
        btstack_packet_callback_registration_t g_hci_event_callback_registration;
        btstack_timer_source_t g_request_timer;
        btstack_timer_source_t g_delay_report_timer;
        int g_delay_report_tries = 0;
        uint32_t g_last_signal_event_ms = 0;

        uint8_t g_sdp_a2dp_sink_service_buffer[150];
        uint8_t g_sdp_avrcp_target_service_buffer[150];
        uint8_t g_sdp_avrcp_controller_service_buffer[200];

        // Two SBC stream endpoints ("last one wins": see btstack_config.h), each with its own configuration
        constexpr int NUM_STREAM_ENDPOINTS = 2;
        uint8_t g_media_sbc_codec_configuration[NUM_STREAM_ENDPOINTS][4];
        a2dp_connection_t g_a2dp = { };
        uint16_t g_avrcp_cid = 0;
        uint8_t g_source_volume = DEFAULT_VOLUME; // As the source set it; applied unless FIXED_FULL_VOLUME
        bd_addr_t g_volume_addr = { };            // The source g_source_volume belongs to
        bool g_volume_decided = false;            // It set a volume, or check_source_volume() chose one

        // Volumes of the sources before it, latest first, so that each gets its own back. Not kept over a restart
        struct source_volume
        {
            bd_addr_t addr;
            uint8_t volume;
            bool used;
        };
        source_volume g_source_volumes[NVM_NUM_LINK_KEYS] = { };

        bool g_usb_playing = false;               // Audio from the computer, while no source streams
        std::atomic<usb::speaker> g_usb_speaker{ usb::speaker::unknown }; // Written here, read by core 0
        bool g_usb_heard = false;                 // It is heard, or was last: its preset and loudness apply
        uint8_t g_usb_volume = 0;

        uint32_t g_stream_started_ms = 0;
        uint32_t g_avrcp_connected_ms = 0;
        bool g_pairing_window = false;            // Discoverable until g_pairing_window_end_ms (button click)
        uint32_t g_pairing_window_end_ms = 0;
        bool g_discoverable = false;              // As last set by update_discoverable()
        bool g_bootsel_pressed = false;

        // Preferred device reconnect
        btstack_timer_source_t g_reconnect_timer;
        btstack_timer_source_t g_avrcp_connect_timer;
        bd_addr_t g_preferred_addr;
        bool g_has_preferred = false;
        bool g_no_preferred = false;              // Chosen on the settings page: none, also not the next to connect
        bool g_reconnect_paused = false;          // After a deliberate disconnect, until the preferred device connects
        bool g_preferred_unpaired_logged = false;
        // Paired devices, as the settings page shows them
        device_names::list g_names;
        btstack_timer_source_t g_name_timer;
        settings::device g_devices[device_names::MAX_DEVICES];
        static_assert(device_names::MAX_DEVICES >= NVM_NUM_LINK_KEYS);
        unsigned g_devices_revision = 0;

        char g_local_name[settings::BLUETOOTH_NAME_SIZE] = BT_DEVICE_NAME; // BTstack keeps a pointer to it
        static_assert(sizeof(BT_DEVICE_NAME) <= settings::BLUETOOTH_NAME_SIZE);

        // Device to connect to because the settings page asked for it, until that has worked or failed
        bd_addr_t g_wanted_addr;
        bool g_wanted = false;
        bool g_wanted_started = false;            // g_outgoing_cid is this attempt
        uint8_t g_wanted_failure = ERROR_CODE_SUCCESS; // Why the last one failed

        uint16_t g_outgoing_cid = 0;              // Our connection attempt in progress
        int g_acl_count = 0;                      // Baseband links up, also those without A2DP (yet, or any more)
        hci_con_handle_t g_source_con_handle = HCI_CON_HANDLE_INVALID; // Current or last source's link, kept after
        bd_addr_t g_source_addr;                                       // A2DP closes, for the disconnect reason

        // SBC decoder
        const btstack_sbc_decoder_t* g_sbc_decoder = nullptr;
        btstack_sbc_decoder_bluedroid_t g_sbc_decoder_context;

        // Ring buffer for SBC frames, each stored after a byte with its size: a source can change the frame size
        // while frames of the old size are still waiting
        static_assert(MAX_SBC_FRAME_SIZE <= UINT8_MAX);
        uint8_t g_sbc_frame_storage[(OPTIMAL_FRAMES_MAX + ADDITIONAL_FRAMES) * (1 + MAX_SBC_FRAME_SIZE)];
        btstack_ring_buffer_t g_sbc_frame_ring_buffer;
        int g_sbc_frames_buffered = 0;
        int g_sbc_frame_size = 0; // Of the latest packet

        // Overflow buffer for decoded audio not taken by the current playback request (resampling adds frames)
        uint8_t g_decoded_audio_storage[RESAMPLE_OUTPUT_FRAMES * BYTES_PER_FRAME];
        btstack_ring_buffer_t g_decoded_audio_ring_buffer;

        bool g_media_initialized = false;
        bool g_audio_stream_started = false;
        btstack_resample_t g_resample_instance;
        uint32_t g_resampling_min_factor = 0;

        // The playback request being filled while SBC frames are decoded
        int16_t* g_request_buffer = nullptr;
        int g_request_frames = 0;

        // Sound settings. A command arrives from core 0 as a whole line; the reply buffer belongs to core 0 while
        // g_settings_replies holds an entry
        static_assert(sizeof(SOUND_PRESETS) / sizeof(SOUND_PRESETS[0]) == settings::NUM_BUILT_IN);
        // Flash bank of 4 KB: the settings twice while they are being replaced, the names and 16 link keys of 36 bytes
        static_assert(2 * sizeof(settings::data) + 2 * sizeof(settings::loudness_data) + 2 * sizeof(settings::widths_data) +
                      sizeof(device_names::data) + NVM_NUM_LINK_KEYS * 36 + 200 <= 4096);
        settings::store g_settings(SOUND_PRESETS);
        queue_t g_settings_lines;   // core 0 -> core 1
        queue_t g_settings_replies; // core 1 -> core 0
        char g_settings_reply[settings::store::REPLY_SIZE];

        #ifdef USE_DEBUG_CONSOLE
            uint32_t g_dry_buffers = 0;      // Output buffers completed with silence because no SBC frames were left
            int g_lowest_frames = INT32_MAX; // Lowest number of SBC frames waiting, since the last status
        #endif

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Events to core 0
        //

        void push_event(event_type type, uint8_t value = 0)
        {
            const event_t ev = { type, value };
            if (!queue_try_add(&g_events, &ev))
                dbg_print("bt: event queue full, dropping event %d\n", (int)type);
        }

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Discoverability: while nothing is paired (first setup), and during the pairing window.
        // Paired devices don't need it: they connect directly, also while we are hidden.
        //

        bool has_pairings()
        {
            btstack_link_key_iterator_t it;
            if (!gap_link_key_iterator_init(&it))
                return false;
            bd_addr_t addr;
            link_key_t key;
            link_key_type_t type;
            const bool any = gap_link_key_iterator_get_next(&it, addr, key, &type) != 0;
            gap_link_key_iterator_done(&it);
            return any;
        }

        // Call whenever an input changes: pairing window, a pairing stored or deleted
        void update_discoverable()
        {
            const bool discoverable = g_pairing_window || !has_pairings();
            gap_discoverable_control(discoverable ? 1 : 0);
            if (discoverable != g_discoverable)
            {
                g_discoverable = discoverable;
                dbg_print("bt: %s\n", discoverable ? "discoverable" : "hidden (paired devices can still connect)");
                push_event(event_type::discoverable, discoverable ? 1 : 0);
            }
        }

        void set_pairing_window(bool open)
        {
            if (open)
                g_pairing_window_end_ms = btstack_run_loop_get_time_ms() + PAIRING_WINDOW_MS;
            if (open != g_pairing_window)
            {
                g_pairing_window = open;
                dbg_print("bt: pairing window %s\n", open ? "open" : "closed");
            }
            update_discoverable();
        }

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Preferred device: the first device ever paired. While no source is connected we connect to it
        // every RECONNECT_INTERVAL_MS, unless it was disconnected deliberately (g_reconnect_paused).
        //

        bool get_tlv(const btstack_tlv_t** impl, void** context)
        {
            btstack_tlv_get_instance(impl, context);
            return *impl != nullptr;
        }

        void load_preferred()
        {
            const btstack_tlv_t* tlv;
            void* context;
            g_has_preferred = get_tlv(&tlv, &context) &&
                              tlv->get_tag(context, PREFERRED_TAG, g_preferred_addr, sizeof(bd_addr_t)) == sizeof(bd_addr_t);
            const bd_addr_t none = { };
            g_no_preferred = g_has_preferred && bd_addr_cmp(g_preferred_addr, none) == 0;
            if (g_no_preferred)
                g_has_preferred = false;
            if (g_has_preferred)
                dbg_print("bt: preferred device %s\n", bd_addr_to_str(g_preferred_addr));
        }

        void set_preferred(const bd_addr_t addr)
        {
            const btstack_tlv_t* tlv;
            void* context;
            if (!get_tlv(&tlv, &context))
                return;
            bd_addr_copy(g_preferred_addr, addr);
            g_has_preferred = true;
            g_no_preferred = false;
            g_preferred_unpaired_logged = false;
            g_devices_revision++;
            tlv->store_tag(context, PREFERRED_TAG, g_preferred_addr, sizeof(bd_addr_t));
            dbg_print("bt: %s is now the preferred device\n", bd_addr_to_str(g_preferred_addr));
        }

        // The first source to connect while none is stored: the first one paired (or, with pairings made by
        // firmware without this feature, the first one to connect after the update)
        void adopt_preferred(const bd_addr_t addr)
        {
            if (!g_has_preferred && !g_no_preferred)
                set_preferred(addr);
        }

        // Stored as an address of zeros
        void set_no_preferred()
        {
            const btstack_tlv_t* tlv;
            void* context;
            if (!get_tlv(&tlv, &context))
                return;
            const bd_addr_t none = { };
            tlv->store_tag(context, PREFERRED_TAG, none, sizeof(none));
            g_has_preferred = false;
            g_no_preferred = true;
            g_devices_revision++;
            dbg_print("bt: no preferred device from now on\n");
        }

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Names of paired devices, asked for when a device connects whose name isn't known
        //

        void load_names()
        {
            const btstack_tlv_t* tlv;
            void* context;
            static device_names::data stored; // Not on the stack, which is small
            const int size = get_tlv(&tlv, &context) ? tlv->get_tag(context, NAMES_TAG, (uint8_t*)&stored, sizeof(stored)) : 0;
            if (size > 0 && !g_names.load(&stored, (size_t)size))
                dbg_print("bt: stored device names not usable\n");
        }

        void save_names()
        {
            const btstack_tlv_t* tlv;
            void* context;
            if (!get_tlv(&tlv, &context) ||
                tlv->store_tag(context, NAMES_TAG, (const uint8_t*)&g_names.current(), sizeof(device_names::data)) != 0)
                dbg_print("bt: saving the device names failed\n");
        }

        void load_local_name()
        {
            const btstack_tlv_t* tlv;
            void* context;
            char stored[settings::BLUETOOTH_NAME_SIZE];
            const int size = get_tlv(&tlv, &context) ? tlv->get_tag(context, LOCAL_NAME_TAG, (uint8_t*)stored, sizeof(stored)) : 0;
            if (size > 0)
                g_settings.load_bluetooth_name(stored, (size_t)size);
        }

        // Only if it has changed: most saves don't change it
        void save_local_name()
        {
            const btstack_tlv_t* tlv;
            void* context;
            if (!get_tlv(&tlv, &context))
                return;
            const char* const name = g_settings.saved_bluetooth_name();
            char stored[settings::BLUETOOTH_NAME_SIZE] = { };
            tlv->get_tag(context, LOCAL_NAME_TAG, (uint8_t*)stored, sizeof(stored));
            if (memcmp(stored, name, sizeof(stored)) == 0)
                return;
            if (name[0] == '\0')
                tlv->delete_tag(context, LOCAL_NAME_TAG);
            else if (tlv->store_tag(context, LOCAL_NAME_TAG, (const uint8_t*)name, sizeof(stored)) != 0)
                dbg_print("bt: saving our name failed\n");
        }

        // Other devices see a changed name at once
        void apply_local_name()
        {
            const char* const name = g_settings.bluetooth_name()[0] != '\0' ? g_settings.bluetooth_name() : BT_DEVICE_NAME;
            if (strcmp(name, g_local_name) == 0)
                return;
            snprintf(g_local_name, sizeof(g_local_name), "%s", name);
            gap_set_local_name(g_local_name);
            dbg_print("bt: our name is now \"%s\"\n", g_local_name);
        }

        void request_name(btstack_timer_source_t* ts)
        {
            if (g_a2dp.a2dp_cid != 0 && g_names.find(g_a2dp.addr) == nullptr)
                gap_remote_name_request(g_a2dp.addr, 2, 0); // Mode and clock offset matter only without a connection
        }

        void start_name_timer()
        {
            btstack_run_loop_remove_timer(&g_name_timer);
            btstack_run_loop_set_timer_handler(&g_name_timer, request_name);
            btstack_run_loop_set_timer(&g_name_timer, NAME_REQUEST_DELAY_MS);
            btstack_run_loop_add_timer(&g_name_timer);
        }

        // Fills g_devices and returns how many there are
        size_t list_paired_devices()
        {
            size_t count = 0;
            btstack_link_key_iterator_t it;
            if (!gap_link_key_iterator_init(&it))
                return 0;
            bd_addr_t addr;
            link_key_t key;
            link_key_type_t type;
            while (count < device_names::MAX_DEVICES && gap_link_key_iterator_get_next(&it, addr, key, &type) != 0)
            {
                settings::device& d = g_devices[count++];
                bd_addr_copy(d.address, addr);
                const char* const name = g_names.find(addr);
                d.name = name != nullptr ? name : "";
                d.preferred = g_has_preferred && bd_addr_cmp(addr, g_preferred_addr) == 0;
            }
            gap_link_key_iterator_done(&it);
            return count;
        }

        void load_settings()
        {
            const btstack_tlv_t* tlv;
            void* context;
            static settings::data stored; // Not on the stack, which is small
            const int size = get_tlv(&tlv, &context) ? tlv->get_tag(context, SETTINGS_TAG, (uint8_t*)&stored, sizeof(stored)) : 0;
            if (size <= 0)
                return;
            if (!g_settings.load(&stored, (size_t)size))
            {
                dbg_print("bt: stored sound settings not usable, using the built-in ones\n");
                return; // The widths belong to them
            }
            settings::widths_data widths;
            const int widths_size = tlv->get_tag(context, WIDTHS_TAG, (uint8_t*)&widths, sizeof(widths));
            if (widths_size > 0 && !g_settings.load_widths(&widths, (size_t)widths_size))
                dbg_print("bt: stored widths not usable\n");
        }

        // Only if it has changed: most saves don't change it. `stored`: what counts as stored when nothing is. T without padding
        template <typename T>
        void save_if_changed(uint32_t tag, const T& wanted, T stored)
        {
            const btstack_tlv_t* tlv;
            void* context;
            if (!get_tlv(&tlv, &context))
                return;
            tlv->get_tag(context, tag, (uint8_t*)&stored, sizeof(stored));
            if (memcmp(&stored, &wanted, sizeof(stored)) != 0 && tlv->store_tag(context, tag, (const uint8_t*)&wanted, sizeof(wanted)) != 0)
                dbg_print("bt: saving settings failed\n");
        }

        void save_settings()
        {
            const btstack_tlv_t* tlv;
            void* context;
            if (!get_tlv(&tlv, &context) ||
                tlv->store_tag(context, SETTINGS_TAG, (const uint8_t*)&g_settings.saved(), sizeof(settings::data)) != 0)
                dbg_print("bt: saving the sound settings failed\n");
            save_if_changed(WIDTHS_TAG, g_settings.saved_widths(), { settings::WIDTHS_VERSION, { } });
        }

        void load_loudness()
        {
            const btstack_tlv_t* tlv;
            void* context;
            settings::loudness_data stored;
            const int size = get_tlv(&tlv, &context) ? tlv->get_tag(context, LOUDNESS_TAG, (uint8_t*)&stored, sizeof(stored)) : 0;
            if (size > 0 && !g_settings.load_loudness(&stored, (size_t)size))
                dbg_print("bt: stored loudness not usable\n");
        }

        void save_loudness()
        {
            save_if_changed(LOUDNESS_TAG, g_settings.saved_loudness(), { settings::LOUDNESS_VERSION, { } });
        }

        void load_usb_speaker()
        {
            const btstack_tlv_t* tlv;
            void* context;
            uint8_t stored;
            g_settings.load_computer(!get_tlv(&tlv, &context) || tlv->get_tag(context, NO_SPEAKER_TAG, &stored, sizeof(stored)) <= 0);
            g_usb_speaker = g_settings.is_computer_on() ? usb::speaker::on : usb::speaker::off;
        }

        void save_usb_speaker()
        {
            const btstack_tlv_t* tlv;
            void* context;
            if (!get_tlv(&tlv, &context))
                return;
            const uint8_t off = 1;
            if (g_settings.is_computer_on())
                tlv->delete_tag(context, NO_SPEAKER_TAG);
            else if (tlv->store_tag(context, NO_SPEAKER_TAG, &off, sizeof(off)) != 0)
                dbg_print("bt: saving the USB speaker setting failed\n");
        }

        // Of the computer, or the source the volume belongs to
        void apply_loudness()
        {
            audio_out::set_loudness(g_settings.loudness(g_usb_heard ? settings::COMPUTER : g_volume_addr));
        }

        const uint8_t* current_source()
        {
            return g_a2dp.a2dp_cid != 0 ? g_a2dp.addr : nullptr;
        }

        size_t active_preset()
        {
            return g_settings.active_preset(g_usb_heard ? settings::COMPUTER : current_source());
        }

        // Each source has its own sound preset; the settings page can choose another one for now
        void apply_sound_preset()
        {
            audio_out::set_preset(g_settings.sound(active_preset()));
        }

        // The computer is heard from now on, or a Bluetooth source
        void set_usb_heard(bool usb)
        {
            if (usb == g_usb_heard)
                return;
            g_usb_heard = usb;
            g_settings.source_connected();
            apply_sound_preset();
            apply_loudness();
        }

        void clear_preferred()
        {
            const btstack_tlv_t* tlv;
            void* context;
            if (get_tlv(&tlv, &context))
                tlv->delete_tag(context, PREFERRED_TAG);
            g_has_preferred = false;
            g_no_preferred = false;
            g_reconnect_paused = false;
            g_devices_revision++;
        }

        bool is_preferred(const bd_addr_t addr)
        {
            return g_has_preferred && bd_addr_cmp(addr, g_preferred_addr) == 0;
        }

        // Its settings are gone already
        void unpair(const uint8_t* address)
        {
            bd_addr_t addr;
            bd_addr_copy(addr, address);
            dbg_print("bt: deleting the pairing with %s\n", bd_addr_to_str(addr));
            gap_drop_link_key_for_bd_addr(addr);
            if (g_names.forget(addr))
                save_names();
            if (is_preferred(addr))
                clear_preferred(); // The next device to connect becomes the preferred one
            if (g_a2dp.a2dp_cid != 0 && bd_addr_cmp(addr, g_a2dp.addr) == 0)
                gap_disconnect(g_a2dp.con_handle);
            g_devices_revision++;
            update_discoverable(); // Discoverable again if nothing is paired any more
        }

        void pause_reconnect(const char* why)
        {
            if (!g_has_preferred || g_reconnect_paused)
                return;
            g_reconnect_paused = true;
            dbg_print("bt: %s: no automatic reconnect until %s connects again or the board restarts\n", why,
                      bd_addr_to_str(g_preferred_addr));
        }

        void disconnect_source()
        {
            // Deliberate: stay disconnected, also from the preferred device
            pause_reconnect("disconnect requested");
            if (g_a2dp.a2dp_cid != 0)
            {
                dbg_print("bt: disconnecting %s\n", bd_addr_to_str(g_a2dp.addr));
                gap_disconnect(g_a2dp.con_handle); // Drops A2DP and AVRCP with the link
            }
            else
            {
                dbg_print("bt: disconnect requested, but no source is connected\n");
            }
        }

        void want_connection(const uint8_t* address)
        {
            if (g_wanted_started)
                return; // One at a time
            bd_addr_copy(g_wanted_addr, address);
            g_wanted = true;
            g_wanted_failure = ERROR_CODE_SUCCESS;
        }

        // Called often: starts the attempt when none to the preferred device is in progress any more. The connected
        // source stays until it has worked, and is then replaced like by any other source that connects.
        void connect_wanted()
        {
            if (!g_wanted || g_wanted_started || g_outgoing_cid != 0)
                return;
            if (g_a2dp.a2dp_cid != 0 && bd_addr_cmp(g_a2dp.addr, g_wanted_addr) == 0)
            {
                g_wanted = false; // It is connected already
                return;
            }
            // Without a free link, SIGNALING_CONNECTION_ESTABLISHED reports the failure before this returns
            g_wanted_started = true;
            const uint8_t status = a2dp_sink_establish_stream(g_wanted_addr, &g_outgoing_cid);
            dbg_print("bt: connecting to %s, as asked, status 0x%02x\n", bd_addr_to_str(g_wanted_addr), status);
            if (status == ERROR_CODE_SUCCESS)
                return;
            if (g_wanted) // Not reported
                g_wanted_failure = status;
            g_wanted = g_wanted_started = false;
            g_outgoing_cid = 0;
        }

        // Also those without A2DP, and those still being set up: BTstack refuses a new one when all are in use
        unsigned links_in_use()
        {
            btstack_linked_list_iterator_t it;
            hci_connections_get_iterator(&it);
            unsigned count = 0;
            for (; btstack_linked_list_iterator_has_next(&it); btstack_linked_list_iterator_next(&it))
                count++;
            return count;
        }

        void switch_usb_speaker();

        void process_settings_commands()
        {
            char line[SETTINGS_LINE_SIZE];
            if (!queue_is_empty(&g_settings_replies) || !queue_try_remove(&g_settings_lines, line))
                return;

            settings::live_status status = { current_source(), g_a2dp.streaming || g_usb_playing,
                                             g_usb_heard ? usb_audio::input.volume() : g_source_volume,
                                             (int)(audio_out::leveller_gain_db() * 10), (int)(cpu_load::recent_pm() / 10),
                                             VERSION_STRING, g_devices, list_paired_devices(),
                                             g_wanted ? g_wanted_addr : nullptr, g_devices_revision, BT_DEVICE_NAME, g_usb_heard,
                                             g_wanted_failure, links_in_use(), MAX_NR_HCI_CONNECTIONS };
            const settings::result result = g_settings.handle(line, status, g_settings_reply, sizeof(g_settings_reply));
            if (result.sound_changed)
                apply_sound_preset();
            if (result.sound_changed || result.save) // Also when a device is forgotten
                apply_loudness();
            apply_local_name();
            if (result.save)
            {
                save_settings();
                save_local_name();
                save_loudness();
            }
            switch_usb_speaker();
            if (result.action == settings::result::unpair)
                unpair(result.address);
            else if (result.action == settings::result::prefer)
            {
                set_preferred(result.address);
                g_reconnect_paused = false;
            }
            else if (result.action == settings::result::prefer_none)
                set_no_preferred();
            else if (result.action == settings::result::connect)
                want_connection(result.address);
            else if (result.action == settings::result::disconnect)
                disconnect_source();

            const uint8_t ready = 1;
            queue_try_add(&g_settings_replies, &ready);
        }

        void reconnect_tick(btstack_timer_source_t* ts)
        {
            btstack_run_loop_set_timer(ts, RECONNECT_INTERVAL_MS);
            btstack_run_loop_add_timer(ts);

            // Only while nothing at all is connected or connecting, and not while a new device may be pairing
            if (!g_has_preferred || g_reconnect_paused || g_pairing_window || g_a2dp.a2dp_cid != 0 ||
                g_outgoing_cid != 0 || g_acl_count != 0)
                return;

            // Its pairing may have gone (BTstack drops a key the device no longer accepts): it would need pairing
            link_key_t key;
            link_key_type_t type;
            if (!gap_get_link_key_for_bd_addr(g_preferred_addr, key, &type))
            {
                if (!g_preferred_unpaired_logged)
                    dbg_print("bt: preferred device %s is no longer paired, not reconnecting\n", bd_addr_to_str(g_preferred_addr));
                g_preferred_unpaired_logged = true;
                return;
            }

            const uint8_t status = a2dp_sink_establish_stream(g_preferred_addr, &g_outgoing_cid);
            if (status == ERROR_CODE_SUCCESS)
                dbg_print("bt: connecting to preferred device %s\n", bd_addr_to_str(g_preferred_addr));
            else
            {
                g_outgoing_cid = 0;
                dbg_print("bt: connecting to preferred device failed, status 0x%02x\n", status);
            }
        }

        void start_reconnect_timer(uint32_t delay_ms)
        {
            btstack_run_loop_remove_timer(&g_reconnect_timer);
            btstack_run_loop_set_timer_handler(&g_reconnect_timer, reconnect_tick);
            btstack_run_loop_set_timer(&g_reconnect_timer, delay_ms);
            btstack_run_loop_add_timer(&g_reconnect_timer);
        }

        // Sources connect AVRCP (volume) themselves after connecting A2DP. When we connected A2DP, connect it
        // ourselves unless the source has done so by now.
        void avrcp_connect_tick(btstack_timer_source_t* ts)
        {
            if (g_a2dp.a2dp_cid == 0 || !g_a2dp.outgoing || g_avrcp_cid != 0)
                return;
            uint16_t cid;
            const uint8_t status = avrcp_connect(g_a2dp.addr, &cid);
            if (status == ERROR_CODE_SUCCESS)
                dbg_print("bt: connecting AVRCP\n");
            else
                dbg_print("bt: AVRCP connect failed, status 0x%02x\n", status);
        }

        void start_avrcp_connect_timer()
        {
            btstack_run_loop_remove_timer(&g_avrcp_connect_timer);
            btstack_run_loop_set_timer_handler(&g_avrcp_connect_timer, avrcp_connect_tick);
            btstack_run_loop_set_timer(&g_avrcp_connect_timer, AVRCP_CONNECT_DELAY_MS);
            btstack_run_loop_add_timer(&g_avrcp_connect_timer);
        }

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Volume
        //

        void apply_volume()
        {
            const uint8_t volume = g_usb_playing ? g_usb_volume : g_source_volume;
            btstack_audio_sink_get_instance()->set_volume(FIXED_FULL_VOLUME ? 127 : volume);
        }

        void set_volume(uint8_t volume, bool notify_source)
        {
            volume = btstack_min(volume, 127);
            g_source_volume = volume;
            apply_volume();
            if (notify_source && g_avrcp_cid != 0)
                avrcp_target_volume_changed(g_avrcp_cid, volume);
            push_event(event_type::volume, volume);
        }

        void remember_source_volume()
        {
            // Move the entries before its old one, or all but the last, down by one and put it first
            size_t i = 0;
            while (i < NVM_NUM_LINK_KEYS - 1 && g_source_volumes[i].used && bd_addr_cmp(g_source_volumes[i].addr, g_volume_addr) != 0)
                i++;
            for (; i > 0; i--)
                g_source_volumes[i] = g_source_volumes[i - 1];
            bd_addr_copy(g_source_volumes[0].addr, g_volume_addr);
            g_source_volumes[0].volume = g_source_volume;
            g_source_volumes[0].used = true;
        }

        // A source connected (A2DP or AVRCP, whichever comes first): don't inherit another source's volume, but go
        // back to its own. Some sources (a TV) take over the volume we report, so the default would make theirs jump.
        void begin_source_volume(const uint8_t* addr)
        {
            if (bd_addr_cmp(addr, g_volume_addr) == 0)
                return; // Its second profile, or the same source again: keep its volume
            if (g_volume_decided)
                remember_source_volume();
            bd_addr_copy(g_volume_addr, addr);
            apply_loudness();
            g_volume_decided = false;
            uint8_t volume = DEFAULT_VOLUME;
            for (const source_volume& known : g_source_volumes)
            {
                if (known.used && bd_addr_cmp(known.addr, addr) == 0)
                {
                    volume = known.volume;
                    g_volume_decided = true;
                    break;
                }
            }
            set_volume(volume, false);
        }

        // Some sources (Echo Dot) scale the audio themselves and never set our volume: play those at full scale.
        // Sources that watch our volume do use it, so theirs is left alone.
        void check_source_volume()
        {
            if (g_volume_decided || !g_a2dp.streaming)
                return;
            const uint32_t now = btstack_run_loop_get_time_ms();
            const uint32_t streaming_ms = now - g_stream_started_ms;
            if (g_avrcp_cid == 0)
            {
                if (streaming_ms < VOLUME_WAIT_NO_AVRCP_MS)
                    return; // AVRCP can come seconds after the stream
            }
            else if (streaming_ms < VOLUME_WAIT_MS || now - g_avrcp_connected_ms < VOLUME_WAIT_MS)
            {
                return;
            }

            g_volume_decided = true;
            const avrcp_connection_t* avrcp = g_avrcp_cid == 0 ? nullptr
                : avrcp_get_connection_for_avrcp_cid_for_role(AVRCP_TARGET, g_avrcp_cid);
            if (avrcp != nullptr && (avrcp->notifications_enabled & (1 << AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED)) != 0)
            {
                dbg_print("bt: source set no volume but watches ours, staying at %u/127\n", g_source_volume);
                return;
            }
            dbg_print("bt: source doesn't set a volume, playing at full scale\n");
            set_volume(127, true);
        }

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Media processing: SBC frames in, PCM out through audio_out
        //

        void playback_handler(int16_t* buffer, uint16_t num_audio_frames, const btstack_audio_context_t* context)
        {
            // Called by audio_out on the BTstack run loop
            if (g_sbc_frame_size == 0)
            {
                memset(buffer, 0, num_audio_frames * BYTES_PER_FRAME);
                return;
            }

            // First fill from the decoded audio left over from last time
            uint32_t bytes_read = 0;
            btstack_ring_buffer_read(&g_decoded_audio_ring_buffer, (uint8_t*)buffer, num_audio_frames * BYTES_PER_FRAME, &bytes_read);
            buffer += bytes_read / sizeof(int16_t);
            num_audio_frames -= bytes_read / BYTES_PER_FRAME;

            // Then decode SBC frames; handle_pcm_data() writes them into the request
            g_request_buffer = buffer;
            g_request_frames = num_audio_frames;
            while (g_request_frames > 0 && g_sbc_frames_buffered > 0)
            {
                uint8_t frame_size = 0;
                uint8_t sbc_frame[MAX_SBC_FRAME_SIZE];
                btstack_ring_buffer_read(&g_sbc_frame_ring_buffer, &frame_size, 1, &bytes_read);
                btstack_ring_buffer_read(&g_sbc_frame_ring_buffer, sbc_frame, frame_size, &bytes_read);
                g_sbc_frames_buffered--;
                g_sbc_decoder->decode_signed_16(&g_sbc_decoder_context, 0, sbc_frame, frame_size);
            }

            #ifdef USE_DEBUG_CONSOLE
                if (g_request_frames > 0)
                    g_dry_buffers++;
                g_lowest_frames = btstack_min(g_lowest_frames, g_sbc_frames_buffered);
            #endif
        }

        void handle_pcm_data(int16_t* data, int num_audio_frames, int num_channels, int sample_rate, void* context)
        {
            // Resample into the request buffer, with some additional space for resampling
            int16_t output_buffer[RESAMPLE_OUTPUT_FRAMES * NUM_CHANNELS];
            const uint32_t resampled_frames = btstack_resample_block(&g_resample_instance, data, num_audio_frames, output_buffer);

            const int frames_to_copy = btstack_min(resampled_frames, g_request_frames);
            memcpy(g_request_buffer, output_buffer, frames_to_copy * BYTES_PER_FRAME);
            g_request_frames -= frames_to_copy;
            g_request_buffer += frames_to_copy * NUM_CHANNELS;

            // Keep the rest for the next request
            const int frames_to_store = resampled_frames - frames_to_copy;
            if (frames_to_store > 0)
            {
                if (btstack_ring_buffer_write(&g_decoded_audio_ring_buffer, (uint8_t*)&output_buffer[frames_to_copy * NUM_CHANNELS],
                                              frames_to_store * BYTES_PER_FRAME) != ERROR_CODE_SUCCESS)
                    dbg_print("bt: PCM ring buffer full\n");
            }
        }

        void media_processing_init(const sbc_configuration_t* configuration)
        {
            if (g_media_initialized)
                return;

            g_sbc_decoder = btstack_sbc_decoder_bluedroid_init_instance(&g_sbc_decoder_context);
            g_sbc_decoder->configure(&g_sbc_decoder_context, SBC_MODE_STANDARD, handle_pcm_data, nullptr);

            btstack_ring_buffer_init(&g_sbc_frame_ring_buffer, g_sbc_frame_storage, sizeof(g_sbc_frame_storage));
            g_sbc_frames_buffered = 0;
            btstack_ring_buffer_init(&g_decoded_audio_ring_buffer, g_decoded_audio_storage, sizeof(g_decoded_audio_storage));
            btstack_resample_init(&g_resample_instance, configuration->num_channels);
            g_resampling_min_factor = btstack_resample_get_min_factor_for_output_capacity(SBC_MAX_AUDIO_FRAMES_PER_BLOCK, RESAMPLE_OUTPUT_FRAMES);

            const btstack_audio_sink_t* audio = btstack_audio_sink_get_instance();
            audio->init(NUM_CHANNELS, configuration->sampling_frequency, &playback_handler);

            g_audio_stream_started = false;
            g_media_initialized = true;
        }

        void media_processing_start()
        {
            if (!g_media_initialized)
                return;

            btstack_audio_sink_get_instance()->start_stream();
            g_audio_stream_started = true;
        }

        void media_processing_pause()
        {
            if (!g_media_initialized)
                return;

            g_audio_stream_started = false;
            btstack_audio_sink_get_instance()->stop_stream();

            // Discard pending data
            btstack_ring_buffer_reset(&g_decoded_audio_ring_buffer);
            btstack_ring_buffer_reset(&g_sbc_frame_ring_buffer);
            g_sbc_frames_buffered = 0;
        }

        void media_processing_close()
        {
            if (!g_media_initialized)
                return;

            g_media_initialized = false;
            g_audio_stream_started = false;
            g_sbc_frame_size = 0;

            btstack_audio_sink_get_instance()->close();
        }

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Audio from the computer over USB: played while no source streams
        //

        void usb_playback_handler(int32_t* samples, size_t num_frames)
        {
            usb_audio::input.read(samples, num_frames); // The rest stays silent
        }

        void start_usb_playback()
        {
            dbg_print("bt: playing from USB, %lu Hz, %u bit\n", (unsigned long)usb_audio::input.sample_rate(), usb_audio::input.bits());
            media_processing_close(); // Of a paused source: it starts again with the stream
            g_usb_playing = true;
            g_usb_volume = usb_audio::input.volume();
            apply_volume();
            set_usb_heard(true);
            usb_audio::input.start();
            audio_out::init_stream(usb_audio::input.sample_rate(), &usb_playback_handler);
            btstack_audio_sink_get_instance()->start_stream();
        }

        void stop_usb_playback()
        {
            if (!g_usb_playing)
                return;
            dbg_print("bt: playing from USB ended\n");
            btstack_audio_sink_get_instance()->close();
            usb_audio::input.stop();
            g_usb_playing = false;
            apply_volume();
        }

        // Called often. A source that starts to stream stops it right away (A2DP_SUBEVENT_STREAM_STARTED)
        void update_usb_playback()
        {
            const uint32_t now = btstack_run_loop_get_time_ms();
            if (g_usb_playing && usb_audio::input.is_finished(now))
                stop_usb_playback();
            if (!g_usb_playing && !g_a2dp.streaming && g_settings.is_computer_on() && usb_audio::input.is_ready(now))
                start_usb_playback();
            if (g_usb_playing && usb_audio::input.volume() != g_usb_volume)
            {
                g_usb_volume = usb_audio::input.volume();
                apply_volume();
            }
        }

        void switch_usb_speaker()
        {
            const usb::speaker wanted = g_settings.is_computer_on() ? usb::speaker::on : usb::speaker::off;
            if (wanted == g_usb_speaker)
                return;
            dbg_print("bt: USB speaker %s\n", wanted == usb::speaker::on ? "on" : "off");
            if (wanted == usb::speaker::off)
            {
                stop_usb_playback();
                set_usb_heard(false);
            }
            save_usb_speaker();
            g_usb_speaker = wanted; // Core 0 does the rest
        }

        bool read_media_data_header(uint8_t* packet, int size, int* offset)
        {
            constexpr int media_header_len = 12; // RTP header without CSRC list
            if (size - *offset < media_header_len)
            {
                dbg_print("bt: media packet too short for its header (%d bytes)\n", size - *offset);
                return false;
            }
            *offset += media_header_len;
            return true;
        }

        bool read_sbc_header(uint8_t* packet, int size, int* offset, int* num_frames)
        {
            if (size - *offset < 1)
            {
                dbg_print("bt: media packet too short for its SBC header\n");
                return false;
            }
            *num_frames = packet[*offset] & 0x0f;
            *offset += 1;
            return *num_frames > 0;
        }

        void handle_l2cap_media_data_packet(uint8_t seid, uint8_t* packet, uint16_t size)
        {
            // Only the current source's stream (a replaced source may still be sending on the other endpoint)
            if (seid != g_a2dp.a2dp_local_seid || !g_media_initialized)
                return;

            int pos = 0;
            int num_frames = 0;
            if (!read_media_data_header(packet, size, &pos))
                return;
            if (!read_sbc_header(packet, size, &pos, &num_frames))
                return;

            const int packet_length = size - pos;
            uint8_t* packet_begin = packet + pos;

            // Store the SBC frames for playback_handler() to decode
            const int frame_size = packet_length / num_frames;
            if (frame_size == 0 || frame_size > MAX_SBC_FRAME_SIZE || packet_length % num_frames != 0)
            {
                dbg_print("bt: media packet dropped, %d SBC frames in %d bytes\n", num_frames, packet_length);
                return;
            }
            if (frame_size != g_sbc_frame_size)
            {
                dbg_print("bt: SBC frame size %d -> %d bytes, %d frames buffered\n", g_sbc_frame_size, frame_size, g_sbc_frames_buffered);
                g_sbc_frame_size = frame_size;
            }
            for (int i = 0; i < num_frames; i++)
            {
                if (btstack_ring_buffer_bytes_free(&g_sbc_frame_ring_buffer) < 1u + frame_size)
                {
                    dbg_print("bt: SBC ring buffer full\n");
                    break;
                }
                uint8_t size_byte = (uint8_t)frame_size;
                btstack_ring_buffer_write(&g_sbc_frame_ring_buffer, &size_byte, 1);
                btstack_ring_buffer_write(&g_sbc_frame_ring_buffer, packet_begin + i * frame_size, frame_size);
                g_sbc_frames_buffered++;
            }

            // Compensate for clock drift between source and DAC by the buffer's fill level
            const int sbc_frames_in_buffer = g_sbc_frames_buffered;
            constexpr uint32_t nominal_factor = 0x10000; // 16.16 fixed point
            constexpr uint32_t compensation = 0x00100;
            uint32_t resampling_factor = nominal_factor;
            if (sbc_frames_in_buffer < OPTIMAL_FRAMES_MIN)
                resampling_factor = nominal_factor - compensation; // stretch samples
            else if (sbc_frames_in_buffer > OPTIMAL_FRAMES_MAX)
                resampling_factor = nominal_factor + compensation; // compress samples
            btstack_assert(resampling_factor >= g_resampling_min_factor);
            btstack_resample_set_factor(&g_resample_instance, resampling_factor);

            // Start playback once enough frames are buffered
            if (!g_audio_stream_started && sbc_frames_in_buffer >= OPTIMAL_FRAMES_MIN)
                media_processing_start();
        }

        ////////////////////////////////////////////////////////////////////////////////////////////
        // BTstack event handlers
        //

        void hci_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t* packet, uint16_t size)
        {
            if (packet_type != HCI_EVENT_PACKET)
                return;

            bd_addr_t address;
            switch (hci_event_packet_get_type(packet))
            {
                case BTSTACK_EVENT_STATE:
                    if (btstack_event_state_get_state(packet) == HCI_STATE_WORKING)
                    {
                        gap_local_bd_addr(address);
                        dbg_print("bt: up as %s\n", bd_addr_to_str(address));
                        update_discoverable();
                        start_reconnect_timer(RECONNECT_FIRST_DELAY_MS);
                    }
                    break;
                case HCI_EVENT_CONNECTION_COMPLETE:
                    if (hci_event_connection_complete_get_status(packet) == ERROR_CODE_SUCCESS)
                        g_acl_count++;
                    break;
                case HCI_EVENT_DISCONNECTION_COMPLETE:
                {
                    if (hci_event_disconnection_complete_get_status(packet) != ERROR_CODE_SUCCESS)
                        break;
                    if (g_acl_count > 0)
                        g_acl_count--;
                    const uint8_t reason = hci_event_disconnection_complete_get_reason(packet);
                    if (hci_event_disconnection_complete_get_connection_handle(packet) != g_source_con_handle)
                        break; // Not the current source's link (a replaced source, a failed attempt)
                    g_source_con_handle = HCI_CON_HANDLE_INVALID;
                    dbg_print("bt: link to %s closed, reason 0x%02x\n", bd_addr_to_str(g_source_addr), reason);
                    // The preferred device disconnecting itself is deliberate; a lost link (out of range, switched
                    // off: supervision timeout 0x08, power off 0x15) is not
                    if (reason == ERROR_CODE_REMOTE_USER_TERMINATED_CONNECTION && is_preferred(g_source_addr))
                        pause_reconnect("preferred device disconnected");
                    break;
                }
                case HCI_EVENT_LINK_KEY_NOTIFICATION:
                    // BTstack has stored the new pairing by now: hide again unless the pairing window is open
                    hci_event_link_key_request_get_bd_addr(packet, address); // Same layout; BTstack's hci.c does this too
                    dbg_print("bt: paired with %s\n", bd_addr_to_str(address));
                    g_devices_revision++;
                    update_discoverable();
                    break;
                case HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE:
                {
                    constexpr uint16_t NAME_OFFSET = 9; // Header, status, address
                    if (size <= NAME_OFFSET || hci_event_remote_name_request_complete_get_status(packet) != ERROR_CODE_SUCCESS)
                        break;
                    hci_event_remote_name_request_complete_get_bd_addr(packet, address);
                    if (!g_names.learn(address, hci_event_remote_name_request_complete_get_remote_name(packet), size - NAME_OFFSET))
                        break;
                    dbg_print("bt: %s is \"%s\"\n", bd_addr_to_str(address), g_names.find(address));
                    g_devices_revision++;
                    save_names();
                    break;
                }
                case HCI_EVENT_PIN_CODE_REQUEST:
                    // Legacy pairing (sources older than Bluetooth 2.1) is not supported
                    hci_event_pin_code_request_get_bd_addr(packet, address);
                    dbg_print("bt: PIN code request from %s, rejected (legacy pairing)\n", bd_addr_to_str(address));
                    gap_pin_code_negative(address);
                    break;
                case HCI_EVENT_USER_CONFIRMATION_REQUEST:
                    // Secure Simple Pairing, "Just Works": accept any source, but only while we are discoverable.
                    // Being hidden isn't enough: a device that knows our address can still connect and ask.
                    hci_event_user_confirmation_request_get_bd_addr(packet, address);
                    if (!g_discoverable)
                    {
                        dbg_print("bt: pairing with %s refused, pairing window closed\n", bd_addr_to_str(address));
                        gap_ssp_confirmation_negative(address);
                        break;
                    }
                    dbg_print("bt: pairing with %s\n", bd_addr_to_str(address));
                    gap_ssp_confirmation_response(address);
                    break;
                default:
                    break;
            }
        }

        // Sends the initial delay report. When the source configures the stream (Windows, phones), it goes out
        // right after the configuration, before the source opens the stream: Windows drops the connection
        // without it. The SBC configuration event comes before BTstack has accepted the configuration, so the
        // first tries may be refused until the stream endpoint is configured.
        // When BTstack configures the stream itself (the source didn't, e.g. after a takeover), the report waits
        // until the stream is established: BTstack tracks one outstanding command per connection, and a delay
        // report sent between its SET_CONFIGURATION and OPEN makes it misfile OPEN's answer and never open the
        // media channel.
        void send_delay_report(btstack_timer_source_t* ts)
        {
            if (g_a2dp.a2dp_cid == 0)
                return;
            const uint8_t status = a2dp_sink_delay_report(g_a2dp.a2dp_cid, g_a2dp.a2dp_local_seid, DELAY_REPORT_100US);
            if (status == ERROR_CODE_SUCCESS)
            {
                dbg_print("bt: delay report sent (%u.%u ms)\n", DELAY_REPORT_100US / 10, DELAY_REPORT_100US % 10);
                return;
            }
            if (++g_delay_report_tries < DELAY_REPORT_MAX_TRIES)
            {
                btstack_run_loop_set_timer(ts, DELAY_REPORT_RETRY_MS);
                btstack_run_loop_add_timer(ts);
            }
            else
                dbg_print("bt: delay report not sent, status 0x%02x\n", status);
        }

        void start_delay_report()
        {
            g_delay_report_tries = 0;
            btstack_run_loop_remove_timer(&g_delay_report_timer);
            btstack_run_loop_set_timer_handler(&g_delay_report_timer, send_delay_report);
            btstack_run_loop_set_timer(&g_delay_report_timer, DELAY_REPORT_RETRY_MS);
            btstack_run_loop_add_timer(&g_delay_report_timer);
        }

        void a2dp_sink_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t* packet, uint16_t size)
        {
            if (packet_type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != HCI_EVENT_A2DP_META)
                return;

            // "Last one wins": a second source's A2DP connection replaces the current one (see
            // SIGNALING_CONNECTION_ESTABLISHED). While the old one is being disconnected both exist, so events
            // from a connection other than g_a2dp's are ignored, apart from its release.
            uint8_t status;
            switch (packet[2])
            {
                case A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED:
                {
                    status = a2dp_subevent_signaling_connection_established_get_status(packet);
                    a2dp_connection_t incoming = { };
                    a2dp_subevent_signaling_connection_established_get_bd_addr(packet, incoming.addr);
                    incoming.a2dp_cid = a2dp_subevent_signaling_connection_established_get_a2dp_cid(packet);
                    incoming.con_handle = a2dp_subevent_signaling_connection_established_get_con_handle(packet);
                    incoming.outgoing = g_outgoing_cid != 0 && incoming.a2dp_cid == g_outgoing_cid;
                    if (incoming.outgoing)
                        g_outgoing_cid = 0;
                    const bool wanted = incoming.outgoing && g_wanted_started;
                    if (wanted)
                        g_wanted = g_wanted_started = false;
                    if (status != ERROR_CODE_SUCCESS)
                    {
                        if (wanted)
                        {
                            g_wanted_failure = status;
                            dbg_print("bt: connecting to %s failed, status 0x%02x\n", bd_addr_to_str(incoming.addr), status);
                        }
                        else if (incoming.outgoing)
                            dbg_print("bt: preferred device not reachable (status 0x%02x), next try in %lu s\n", status,
                                      (unsigned long)(RECONNECT_INTERVAL_MS / 1000));
                        else
                            dbg_print("bt: A2DP connection failed, status 0x%02x\n", status);
                        break;
                    }
                    if (incoming.outgoing && !wanted && (g_a2dp.a2dp_cid != 0 || g_reconnect_paused))
                    {
                        // Another source connected, or a disconnect was asked for, while we were connecting
                        dbg_print("bt: dropping our connection to the preferred device, no longer wanted\n");
                        if (incoming.con_handle != g_a2dp.con_handle)
                            gap_disconnect(incoming.con_handle);
                        break;
                    }

                    if (g_a2dp.a2dp_cid != 0 && g_a2dp.a2dp_cid != incoming.a2dp_cid)
                    {
                        // Another source is connected: drop it and take the new one
                        // bd_addr_to_str() returns one static buffer, so copy the first address
                        char new_addr[18];
                        snprintf(new_addr, sizeof(new_addr), "%s", bd_addr_to_str(incoming.addr));
                        dbg_print("bt: %s takes over, disconnecting %s\n", new_addr, bd_addr_to_str(g_a2dp.addr));
                        (void)new_addr;
                        if (g_a2dp.streaming)
                            push_event(event_type::stream_stopped);
                        media_processing_close();
                        if (g_a2dp.con_handle != incoming.con_handle)
                            gap_disconnect(g_a2dp.con_handle); // Drops its A2DP and AVRCP with the link
                    }

                    g_a2dp = incoming;
                    g_source_con_handle = g_a2dp.con_handle;
                    bd_addr_copy(g_source_addr, g_a2dp.addr);
                    dbg_print("bt: A2DP connected to %s%s\n", bd_addr_to_str(g_a2dp.addr), g_a2dp.outgoing ? " (by us)" : "");
                    begin_source_volume(g_a2dp.addr);
                    if (!g_usb_playing) // Otherwise the computer is heard until the source streams
                    {
                        g_usb_heard = false;
                        g_settings.source_connected();
                        apply_sound_preset();
                        apply_loudness();
                    }
                    adopt_preferred(g_a2dp.addr);
                    if (is_preferred(g_a2dp.addr) && g_reconnect_paused)
                    {
                        g_reconnect_paused = false;
                        dbg_print("bt: preferred device is back, automatic reconnect resumed\n");
                    }
                    if (g_a2dp.outgoing)
                        start_avrcp_connect_timer();
                    start_name_timer();
                    push_event(event_type::connected);
                    set_pairing_window(false); // A source connected: the window has done its job
                    break;
                }

                case A2DP_SUBEVENT_SIGNALING_CAPABILITIES_DONE:
                    // Only comes when BTstack queries the source's endpoints, i.e. BTstack configures the stream
                    if (a2dp_subevent_signaling_capabilities_done_get_a2dp_cid(packet) == g_a2dp.a2dp_cid)
                        g_a2dp.we_configure = true;
                    break;

                case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_OTHER_CONFIGURATION:
                    dbg_print("bt: source offered a non-SBC codec, not supported\n");
                    break;

                case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION:
                {
                    if (a2dp_subevent_signaling_media_codec_sbc_configuration_get_a2dp_cid(packet) != g_a2dp.a2dp_cid)
                        break;
                    sbc_configuration_t& cfg = g_a2dp.sbc_configuration;
                    cfg.reconfigure = a2dp_subevent_signaling_media_codec_sbc_configuration_get_reconfigure(packet);
                    cfg.num_channels = a2dp_subevent_signaling_media_codec_sbc_configuration_get_num_channels(packet);
                    cfg.sampling_frequency = a2dp_subevent_signaling_media_codec_sbc_configuration_get_sampling_frequency(packet);
                    cfg.block_length = a2dp_subevent_signaling_media_codec_sbc_configuration_get_block_length(packet);
                    cfg.subbands = a2dp_subevent_signaling_media_codec_sbc_configuration_get_subbands(packet);
                    cfg.min_bitpool_value = a2dp_subevent_signaling_media_codec_sbc_configuration_get_min_bitpool_value(packet);
                    cfg.max_bitpool_value = a2dp_subevent_signaling_media_codec_sbc_configuration_get_max_bitpool_value(packet);

                    // Bluetooth spec values are 1-based, the SBC decoder's are 0-based
                    const uint8_t allocation_method = a2dp_subevent_signaling_media_codec_sbc_configuration_get_allocation_method(packet);
                    cfg.allocation_method = (btstack_sbc_allocation_method_t)(allocation_method - 1);

                    switch (a2dp_subevent_signaling_media_codec_sbc_configuration_get_channel_mode(packet))
                    {
                        case AVDTP_CHANNEL_MODE_JOINT_STEREO: cfg.channel_mode = SBC_CHANNEL_MODE_JOINT_STEREO; break;
                        case AVDTP_CHANNEL_MODE_STEREO:       cfg.channel_mode = SBC_CHANNEL_MODE_STEREO; break;
                        case AVDTP_CHANNEL_MODE_DUAL_CHANNEL: cfg.channel_mode = SBC_CHANNEL_MODE_DUAL_CHANNEL; break;
                        case AVDTP_CHANNEL_MODE_MONO:         cfg.channel_mode = SBC_CHANNEL_MODE_MONO; break;
                        default: btstack_assert(false); break;
                    }

                    dbg_print("bt: SBC %u Hz, %u channels, mode %d, %u blocks, %u subbands, bitpool %u-%u\n",
                              cfg.sampling_frequency, cfg.num_channels, (int)cfg.channel_mode, cfg.block_length,
                              cfg.subbands, cfg.min_bitpool_value, cfg.max_bitpool_value);

                    g_a2dp.a2dp_local_seid = a2dp_subevent_signaling_media_codec_sbc_configuration_get_local_seid(packet);
                    if (g_a2dp.we_configure)
                        g_a2dp.delay_report_after_open = true;
                    else
                        start_delay_report();
                    break;
                }

                case A2DP_SUBEVENT_STREAM_ESTABLISHED:
                    if (a2dp_subevent_stream_established_get_a2dp_cid(packet) != g_a2dp.a2dp_cid)
                        break;
                    status = a2dp_subevent_stream_established_get_status(packet);
                    if (status != ERROR_CODE_SUCCESS)
                    {
                        dbg_print("bt: A2DP stream failed, status 0x%02x\n", status);
                        break;
                    }
                    g_a2dp.a2dp_local_seid = a2dp_subevent_stream_established_get_local_seid(packet);
                    dbg_print("bt: A2DP stream established\n");
                    if (g_a2dp.delay_report_after_open)
                    {
                        g_a2dp.delay_report_after_open = false;
                        start_delay_report();
                    }
                    break;

                case A2DP_SUBEVENT_STREAM_STARTED:
                    if (a2dp_subevent_stream_started_get_a2dp_cid(packet) != g_a2dp.a2dp_cid)
                        break;
                    dbg_print("bt: stream started\n");
                    g_a2dp.streaming = true;
                    g_stream_started_ms = btstack_run_loop_get_time_ms();
                    stop_usb_playback();
                    set_usb_heard(false);
                    if (g_a2dp.sbc_configuration.reconfigure)
                        media_processing_close();
                    media_processing_init(&g_a2dp.sbc_configuration); // Playback starts once the buffer has filled
                    push_event(event_type::stream_started);
                    break;

                case A2DP_SUBEVENT_STREAM_SUSPENDED:
                    if (a2dp_subevent_stream_suspended_get_a2dp_cid(packet) != g_a2dp.a2dp_cid)
                        break;
                    dbg_print("bt: stream paused\n");
                    g_a2dp.streaming = false;
                    media_processing_pause();
                    push_event(event_type::stream_stopped);
                    break;

                case A2DP_SUBEVENT_STREAM_RELEASED:
                    if (a2dp_subevent_stream_released_get_a2dp_cid(packet) != g_a2dp.a2dp_cid)
                        break; // The replaced source's stream: already closed at takeover
                    dbg_print("bt: stream released\n");
                    g_a2dp.streaming = false;
                    media_processing_close();
                    push_event(event_type::stream_stopped);
                    break;

                case A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED:
                    if (a2dp_subevent_signaling_connection_released_get_a2dp_cid(packet) != g_a2dp.a2dp_cid)
                    {
                        dbg_print("bt: replaced source disconnected\n");
                        break;
                    }
                    dbg_print("bt: A2DP disconnected\n");
                    g_a2dp = { };
                    media_processing_close();
                    update_discoverable();
                    push_event(event_type::disconnected);
                    break;

                default:
                    break;
            }
        }

        void avrcp_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t* packet, uint16_t size)
        {
            if (packet_type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META)
                return;

            switch (packet[2])
            {
                case AVRCP_SUBEVENT_CONNECTION_ESTABLISHED:
                {
                    const uint8_t status = avrcp_subevent_connection_established_get_status(packet);
                    if (status != ERROR_CODE_SUCCESS)
                    {
                        dbg_print("bt: AVRCP connection failed, status 0x%02x\n", status);
                        g_avrcp_cid = 0;
                        break;
                    }
                    g_avrcp_cid = avrcp_subevent_connection_established_get_avrcp_cid(packet); // The newest source's
                    g_avrcp_connected_ms = btstack_run_loop_get_time_ms();
                    dbg_print("bt: AVRCP connected\n");
                    bd_addr_t addr;
                    avrcp_subevent_connection_established_get_bd_addr(packet, addr);
                    begin_source_volume(addr);

                    // Let the source control our volume (AVRCP absolute volume), starting from the current one
                    avrcp_target_support_event(g_avrcp_cid, AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED);
                    avrcp_target_volume_changed(g_avrcp_cid, g_source_volume);
                    break;
                }
                case AVRCP_SUBEVENT_CONNECTION_RELEASED:
                    if (avrcp_subevent_connection_released_get_avrcp_cid(packet) != g_avrcp_cid)
                        break; // The replaced source's
                    dbg_print("bt: AVRCP disconnected\n");
                    g_avrcp_cid = 0;
                    break;
                default:
                    break;
            }
        }

        void avrcp_controller_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t* packet, uint16_t size)
        {
            // We send no commands to the source; the controller role exists for the SDP record sources expect
        }

        void avrcp_target_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t* packet, uint16_t size)
        {
            if (packet_type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META)
                return;

            switch (packet[2])
            {
                case AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED:
                {
                    if (avrcp_subevent_notification_volume_changed_get_avrcp_cid(packet) != g_avrcp_cid)
                        break; // From a source being replaced
                    const uint8_t volume = avrcp_subevent_notification_volume_changed_get_absolute_volume(packet);
                    dbg_print("bt: volume %u/127 from source\n", volume);
                    g_volume_decided = true;
                    set_volume(volume, false);
                    break;
                }
                case AVRCP_SUBEVENT_OPERATION:
                {
                    if (avrcp_subevent_operation_get_button_pressed(packet) == 0 ||
                        avrcp_subevent_operation_get_avrcp_cid(packet) != g_avrcp_cid)
                        break;
                    const uint8_t volume = g_source_volume;
                    const uint8_t operation = avrcp_subevent_operation_get_operation_id(packet);
                    if (operation == AVRCP_OPERATION_ID_VOLUME_UP || operation == AVRCP_OPERATION_ID_VOLUME_DOWN)
                        g_volume_decided = true;
                    switch ((avrcp_operation_id_t)operation)
                    {
                        case AVRCP_OPERATION_ID_VOLUME_UP:   set_volume(btstack_min(volume + 8, 127), true); break;
                        case AVRCP_OPERATION_ID_VOLUME_DOWN: set_volume(volume > 8 ? volume - 8 : 0, true); break;
                        default: break;
                    }
                    break;
                }
                default:
                    break;
            }
        }

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Requests from core 0, and audio activity reports
        //

        #ifdef USE_DEBUG_CONSOLE
        // Covers the time since the last call
        void print_load()
        {
            const cpu_load::report load = cpu_load::get();
            const audio_out::fill_stats fill = audio_out::get_fill_stats();
            printf("cpu: core 1 %lu.%lu%% busy, peak %lu.%lu%%, over the last %lu ms\n",
                   (unsigned long)(load.average_pm / 10), (unsigned long)(load.average_pm % 10),
                   (unsigned long)(load.peak_pm / 10), (unsigned long)(load.peak_pm % 10), (unsigned long)load.period_ms);
            printf("cpu: audio: %lu buffers filled, average %lu us, longest %lu us, of %lu us available\n",
                   (unsigned long)fill.buffers, (unsigned long)fill.average_us, (unsigned long)fill.longest_us,
                   (unsigned long)fill.buffer_us);
            printf("cpu: audio: %lu buffers without enough data (total), SBC frames waiting: %d, lowest %d\n",
                   (unsigned long)g_dry_buffers, g_sbc_frames_buffered, g_lowest_frames == INT32_MAX ? 0 : g_lowest_frames);
            g_lowest_frames = INT32_MAX;
            const int gain = (int)(audio_out::leveller_gain_db() * 10);
            printf("cpu: audio: preset %s, leveller gain %s%d.%d dB\n", g_settings.preset_name(active_preset()),
                   gain < 0 ? "-" : "+", abs(gain) / 10, abs(gain) % 10);
            cpu_load::reset(); // After printing, so the printing doesn't count
            audio_out::reset_fill_stats();
        }
        #endif

        void print_status()
        {
            printf("bt: %s%s, volume %u/127%s, turned down %d dB, audio_out underruns %lu, last signal %lu ms ago\n",
                   g_a2dp.a2dp_cid != 0 ? "connected to " : "not connected",
                   g_a2dp.a2dp_cid != 0 ? bd_addr_to_str(g_a2dp.addr) : "",
                   g_source_volume, FIXED_FULL_VOLUME ? " (not applied: FIXED_FULL_VOLUME)" : "", -g_settings.loudness(g_volume_addr),
                   (unsigned long)audio_out::underrun_count(),
                   audio_out::last_signal_ms() == 0 ? 0ul
                       : (unsigned long)(btstack_run_loop_get_time_ms() - audio_out::last_signal_ms()));
            printf("bt: stream %s, %s, %s, pairing window %s\n", g_a2dp.streaming ? "playing" : "stopped",
                   has_pairings() ? "has pairings" : "nothing paired", g_discoverable ? "discoverable" : "hidden",
                   g_pairing_window ? "open" : "closed");
            if (g_has_preferred)
                printf("bt: preferred device %s, automatic reconnect %s\n", bd_addr_to_str(g_preferred_addr),
                       g_reconnect_paused ? "paused (deliberate disconnect)" : "on");
            else
                printf("bt: no preferred device%s\n", g_no_preferred ? "" : " (the next device to connect becomes it)");
            #ifdef USE_DEBUG_CONSOLE
                print_load();
            #endif
        }

        void process_requests(btstack_timer_source_t* ts)
        {
            uint8_t req;
            while (queue_try_remove(&g_requests, &req))
            {
                switch ((request_type)req)
                {
                    case request_type::disconnect:
                        disconnect_source();
                        break;
                    case request_type::forget_pairings:
                        dbg_print("bt: deleting all pairings\n");
                        gap_delete_all_link_keys();
                        clear_preferred(); // The next device to pair becomes the preferred one
                        g_names.clear();
                        save_names();
                        if (g_a2dp.a2dp_cid != 0)
                            gap_disconnect(g_a2dp.con_handle); // Its pairing is gone too
                        update_discoverable(); // Nothing paired any more: discoverable for setup
                        break;
                    case request_type::status:
                        print_status();
                        break;
                    case request_type::pairing_window:
                        set_pairing_window(true);
                        break;
                    case request_type::next_preset:
                    {
                        const size_t preset = (active_preset() + 1) % g_settings.num_presets();
                        g_settings.use_for_now(preset);
                        apply_sound_preset();
                        dbg_print("bt: sound preset %s\n", g_settings.preset_name(preset));
                        break;
                    }
                }
            }

            // The BOOTSEL button is the user button; core 0 turns its changes into clicks and long presses
            const bool bootsel = bootsel_button::pressed();
            if (bootsel != g_bootsel_pressed)
            {
                g_bootsel_pressed = bootsel;
                push_event(event_type::bootsel, bootsel ? 1 : 0);
            }

            process_settings_commands();
            update_usb_playback();
            connect_wanted();
            check_source_volume();
            cpu_load::sample();

            // Close the pairing window when it runs out
            if (g_pairing_window && (int32_t)(btstack_run_loop_get_time_ms() - g_pairing_window_end_ms) >= 0)
                set_pairing_window(false);

            // Report audio activity to core 0, rate-limited
            const uint32_t now = btstack_run_loop_get_time_ms();
            const uint32_t last_signal = audio_out::last_signal_ms();
            if (last_signal != 0 && now - last_signal < SIGNAL_RECENT_MS && now - g_last_signal_event_ms >= SIGNAL_EVENT_INTERVAL_MS)
            {
                g_last_signal_event_ms = now;
                push_event(event_type::audio_signal);
            }

            btstack_run_loop_set_timer(ts, REQUEST_POLL_MS);
            btstack_run_loop_add_timer(ts);
        }

        bool queue_request(request_type type)
        {
            const uint8_t req = (uint8_t)type;
            return queue_try_add(&g_requests, &req);
        }

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Setup
        //

        void setup()
        {
            l2cap_init();
            sdp_init();

            a2dp_sink_init();
            avrcp_init();
            avrcp_controller_init();
            avrcp_target_init();

            // A2DP sink with two SBC stream endpoints: a source taking over configures the one the current
            // source doesn't hold
            a2dp_sink_register_packet_handler(&a2dp_sink_packet_handler);
            a2dp_sink_register_media_handler(&handle_l2cap_media_data_packet);
            for (int i = 0; i < NUM_STREAM_ENDPOINTS; i++)
            {
                avdtp_stream_endpoint_t* local_stream_endpoint = a2dp_sink_create_stream_endpoint(
                    AVDTP_AUDIO, AVDTP_CODEC_SBC, media_sbc_codec_capabilities, sizeof(media_sbc_codec_capabilities),
                    g_media_sbc_codec_configuration[i], sizeof(g_media_sbc_codec_configuration[i]));
                btstack_assert(local_stream_endpoint != nullptr);
                (void)local_stream_endpoint;
            }

            avrcp_register_packet_handler(&avrcp_packet_handler);
            avrcp_controller_register_packet_handler(&avrcp_controller_packet_handler);
            avrcp_target_register_packet_handler(&avrcp_target_packet_handler);

            // SDP records: A2DP sink (speaker), AVRCP controller (category 1), AVRCP target (category 2: volume)
            memset(g_sdp_a2dp_sink_service_buffer, 0, sizeof(g_sdp_a2dp_sink_service_buffer));
            a2dp_sink_create_sdp_record(g_sdp_a2dp_sink_service_buffer, sdp_create_service_record_handle(),
                                        AVDTP_SINK_FEATURE_MASK_SPEAKER, nullptr, nullptr);
            btstack_assert(de_get_len(g_sdp_a2dp_sink_service_buffer) <= sizeof(g_sdp_a2dp_sink_service_buffer));
            sdp_register_service(g_sdp_a2dp_sink_service_buffer);

            memset(g_sdp_avrcp_controller_service_buffer, 0, sizeof(g_sdp_avrcp_controller_service_buffer));
            avrcp_controller_create_sdp_record(g_sdp_avrcp_controller_service_buffer, sdp_create_service_record_handle(),
                                               1 << AVRCP_CONTROLLER_SUPPORTED_FEATURE_CATEGORY_PLAYER_OR_RECORDER, nullptr, nullptr);
            btstack_assert(de_get_len(g_sdp_avrcp_controller_service_buffer) <= sizeof(g_sdp_avrcp_controller_service_buffer));
            sdp_register_service(g_sdp_avrcp_controller_service_buffer);

            memset(g_sdp_avrcp_target_service_buffer, 0, sizeof(g_sdp_avrcp_target_service_buffer));
            avrcp_target_create_sdp_record(g_sdp_avrcp_target_service_buffer, sdp_create_service_record_handle(),
                                           1 << AVRCP_TARGET_SUPPORTED_FEATURE_CATEGORY_MONITOR_OR_AMPLIFIER, nullptr, nullptr);
            btstack_assert(de_get_len(g_sdp_avrcp_target_service_buffer) <= sizeof(g_sdp_avrcp_target_service_buffer));
            sdp_register_service(g_sdp_avrcp_target_service_buffer);

            // GAP: always connectable (paired sources connect directly) as a loudspeaker, "Just Works" pairing.
            // Discoverable only while nothing is paired or the pairing window is open: update_discoverable(),
            // first called once the stack is up (BTSTACK_EVENT_STATE).
            load_local_name(); // The key-value store is up since cyw43_arch_init()
            gap_set_local_name(g_local_name);
            apply_local_name();
            gap_set_class_of_device(CLASS_OF_DEVICE);
            gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
            gap_discoverable_control(0);
            gap_connectable_control(1);
            gap_set_default_link_policy_settings(LM_LINK_POLICY_ENABLE_ROLE_SWITCH | LM_LINK_POLICY_ENABLE_SNIFF_MODE);
            gap_set_allow_role_switch(true);
            gap_set_page_timeout(PAGE_TIMEOUT);

            g_hci_event_callback_registration.callback = &hci_packet_handler;
            hci_add_event_handler(&g_hci_event_callback_registration);
        }
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Public interface
    //

    void init()
    {
        queue_init(&g_events, sizeof(event_t), EVENT_QUEUE_LEN);
        queue_init(&g_requests, sizeof(uint8_t), REQUEST_QUEUE_LEN);
        queue_init(&g_settings_lines, SETTINGS_LINE_SIZE, 4);
        queue_init(&g_settings_replies, sizeof(uint8_t), 1);
    }

    void main()
    {
        dbg_print("bt: starting on core 1\n");

        if (cyw43_arch_init() != 0) // Also sets up BTstack, its run loop and the link key store in flash
        {
            dbg_print("bt: cyw43_arch_init() failed\n");
            return;
        }
        globals::g_led.init(); // The Pico W LED is on the CYW43

        #ifdef USE_DEBUG_CONSOLE
            if (BTSTACK_LOG)
            {
                hci_dump_init(hci_dump_embedded_stdout_get_instance());
                hci_dump_enable_packet_log(BTSTACK_PACKET_LOG); // Otherwise log_info/log_error lines only
            }
        #endif

        if (!audio_out::init(PIN_I2S_DATA, PIN_I2S_BCLK, SIGNAL_THRESHOLD))
            dbg_print("bt: audio output failed to start, continuing without audio\n");
        btstack_audio_sink_set_instance(audio_out::sink());
        set_volume(DEFAULT_VOLUME, false);

        setup();
        load_settings();
        load_loudness();
        load_usb_speaker();
        load_names();
        apply_sound_preset();
        load_preferred(); // The key-value store is up since cyw43_arch_init(): known before the first status request

        btstack_run_loop_set_timer_handler(&g_request_timer, process_requests);
        btstack_run_loop_set_timer(&g_request_timer, REQUEST_POLL_MS);
        btstack_run_loop_add_timer(&g_request_timer);

        cpu_load::calibrate();

        hci_power_control(HCI_POWER_ON);

        cpu_load::run(); // Blocking. BTstack runs in interrupts, so btstack_run_loop_execute() would only wait here
    }

    bool get_event(event_t* ev)
    {
        return queue_try_remove(&g_events, ev);
    }

    bool request_disconnect()
    {
        return queue_request(request_type::disconnect);
    }

    bool request_pairing_window()
    {
        return queue_request(request_type::pairing_window);
    }

    bool request_forget_pairings()
    {
        return queue_request(request_type::forget_pairings);
    }

    bool request_status()
    {
        return queue_request(request_type::status);
    }

    bool request_settings(const char* line)
    {
        char entry[SETTINGS_LINE_SIZE] = { };
        strncpy(entry, line, sizeof(entry) - 1);
        return queue_try_add(&g_settings_lines, entry);
    }

    const char* settings_reply()
    {
        uint8_t ready;
        return queue_try_peek(&g_settings_replies, &ready) ? g_settings_reply : nullptr;
    }

    void settings_reply_done()
    {
        uint8_t ready;
        queue_try_remove(&g_settings_replies, &ready);
    }

    usb::speaker usb_speaker()
    {
        return g_usb_speaker;
    }

    bool request_next_preset()
    {
        return queue_request(request_type::next_preset);
    }
}
