#pragma once

#include <cstddef>
#include <cstdint>

#include "audio/dsp.h"

/// @brief The sound settings: presets, and which one each Bluetooth source uses. Changed live by text commands from
/// the settings page (web/audio-switch.html) over USB, and saved on request. Pure logic with no Pico SDK dependency, so it
/// is host-tested (tests/settings_test.cpp).
///
/// A command is one line, "@" and a word with whole-number arguments; every command gets one line of JSON back, also
/// starting with "@", so replies stand out from log output. Decimals are sent as tenths (gains, levels, ratio) or
/// hundredths (Q).
///
///   @get                                    all settings, and the paired devices
///   @status                                 what is playing now
///   @spectrum                               the frequency bars; answered on core 0 (main.cpp), not here
///   @use <preset>                           listen to a preset for now, until another source is heard or one connects; changes no settings
///   @default <preset>                       preset for sources not seen before
///   @source <address> <preset>              preset for a source, from the next time it connects
///   @label <address> <name>                 name shown for a source
///   @loudness <address> <dB>                turn a source down, -24 to 0, so that it matches the others; heard at once
///   @forget <address>                       remove a source: its preset, name, loudness and pairing, at once and for good
///   @connect <address>                      connect to a paired device; it replaces the connected one
///   @disconnect                             disconnect the connected source, without reconnecting by itself
///   @prefer <address>                       the paired device to reconnect to by itself, or "none"; from @save on
///   @computer <on>                          0: no speaker for the computer on USB, 1: one again. At once and for good; USB disconnects for a moment
///   @bluetooth <name>                       the name other devices see, or the built-in one without <name>
///   @slider <preset> <slider> <gain>
///   @band <preset> <band> <type> <frequency> <gain> <q>    extra filter, added to the sliders. Type: 0 off, 1 peak, 2 low shelf, 3 high shelf, 4 high-pass
///   @leveller <preset> <on> <threshold> <ratio> <boost> <gate> <attack ms> <release ms>
///   @width <preset> <percent>               how far beyond the speakers sounds seem to come from; 0: off
///   @name <preset> <name>
///   @factory <preset>                       name and equalizer (sliders, filters) back to what it was added as
///   @add <built-in> <name>                  add a preset, starting as this built-in one (0: flat)
///   @copy <preset> <name>                   add a preset, starting as this one is now
///   @remove <preset>                        whatever used it goes back to Flat; later presets move down by one
///   @save, @undo                            store in flash; go back to what is stored
///
/// Preset 0 is always "Flat" and can't be changed or removed.
///
/// The computer that plays over USB is a source too, with the address 00:00:00:00:00:00. It is always in the list, and its
/// preset is heard at once.
namespace settings
{
    constexpr size_t MAX_PRESETS = 10; // With Flat. More also need room in flash: see bt.cpp
    constexpr size_t NUM_BUILT_IN = 4;
    constexpr size_t NUM_BANDS = 4; // Up to 10% of core 1 each, when sharp
    constexpr size_t NUM_SOURCES = 8;
    constexpr uint8_t COMPUTER[6] = { }; // Address of the computer: no Bluetooth device has it

    /// The sliders' bands. The outer ones are shelves, so they also cover everything beyond them.
    struct slider
    {
        dsp::band_type type;
        int16_t label_hz;     // As shown
        int16_t frequency_hz; // Of the filter
        int16_t q;            // Hundredths
    };
    constexpr slider SLIDERS[] = {
        { dsp::band_type::low_shelf, 60, 110, 70 },
        { dsp::band_type::peak, 250, 250, 70 },
        { dsp::band_type::peak, 1000, 1000, 70 },
        { dsp::band_type::peak, 3000, 3000, 70 },
        { dsp::band_type::high_shelf, 10000, 7000, 70 },
    };
    constexpr size_t NUM_SLIDERS = sizeof(SLIDERS) / sizeof(SLIDERS[0]);
    static_assert(NUM_SLIDERS + NUM_BANDS <= dsp::MAX_BANDS);

    /// A built-in preset (board.h)
    struct factory_preset
    {
        const char* name;
        float sliders[NUM_SLIDERS]; // dB
        dsp::leveller_settings leveller;
    };

    // Stored in flash as they are: only fixed-size members, no padding. Change VERSION with the layout: stored
    // settings of another version aren't used
    constexpr uint16_t VERSION = 7;
    constexpr size_t MAX_SLIDERS = 9; // Room for more later
    static_assert(NUM_SLIDERS <= MAX_SLIDERS);

    struct band
    {
        int16_t type;
        int16_t frequency_hz;
        int16_t gain;         // Tenths of a dB
        int16_t q;            // Hundredths
    };

    struct preset
    {
        char name[12];        // Zero-terminated
        char first_name[12];  // As it was added
        int16_t built_in;     // The one it started as
        band bands[NUM_BANDS]; // Extra filters
        int16_t leveller[7];  // On, threshold, ratio, boost, gate (tenths), attack ms, release ms
        int16_t sliders[MAX_SLIDERS]; // Tenths of a dB
    };

    struct source
    {
        uint8_t address[6];
        uint8_t used;
        uint8_t preset;
        char name[16];
    };

    struct data
    {
        uint16_t version;
        uint16_t default_preset;
        uint16_t num_presets;
        preset presets[MAX_PRESETS]; // All zeros after the last one
        source sources[NUM_SOURCES]; // Most recently added first
    };
    static_assert(sizeof(data) == 6 + MAX_PRESETS * (2 * 12 + 2 + NUM_BANDS * 8 + 14 + MAX_SLIDERS * 2) + NUM_SOURCES * 24);

    constexpr size_t BLUETOOTH_NAME_SIZE = 25; // With the 0 at the end

    /// How much sources are turned down, below the volume they set themselves. Only down: one that plays at full scale
    /// has no room above. Stored separately, so it has its own version.
    constexpr int MIN_LOUDNESS = -24; // dB
    constexpr uint16_t LOUDNESS_VERSION = 1;
    constexpr size_t NUM_LOUDNESS = 16; // As many as there can be pairings
    struct loudness_data
    {
        uint16_t version;
        struct
        {
            uint8_t address[6];
            int8_t db;        // 0: not used
        } entries[NUM_LOUDNESS]; // Most recently added first
    };
    static_assert(sizeof(loudness_data) == 2 + NUM_LOUDNESS * 7);

    /// How wide each preset sounds. Stored separately, so that the presets could keep their format.
    constexpr uint16_t WIDTHS_VERSION = 1;
    struct widths_data
    {
        uint16_t version;
        uint8_t percent[MAX_PRESETS]; // 0 for Flat and after the last preset
    };
    static_assert(sizeof(widths_data) == 2 + MAX_PRESETS);

    /// A paired device
    struct device
    {
        uint8_t address[6];
        const char* name; // As the device calls itself (UTF-8, without quotes and backslashes); "" if not known
        bool preferred;   // The one to reconnect to
    };

    /// What is happening now, for @status and @use
    struct live_status
    {
        const uint8_t* source; // Address of the connected Bluetooth source, or nullptr
        bool playing;
        uint8_t volume;        // 0..127
        int gain;              // Leveller and limiter, tenths of a dB
        int load;              // Core 1 load in percent, -1 if not measured
        const char* version;
        const device* devices = nullptr; // Paired
        size_t num_devices = 0;
        const uint8_t* connecting = nullptr; // Address of the device being connected to because of @connect
        unsigned devices_revision = 0;   // Changes with the paired devices, their names and the preferred one
        const char* built_in_name = "";  // Bluetooth name of the Audio Switch, unless it is changed
        bool usb = false;                // The computer is heard over USB, or was last, and not `source`
        uint8_t failure = 0;             // Why the last @connect failed (a BTstack status code), or 0
        unsigned links = 0;              // Bluetooth links in use, also half open ones, out of `max_links`
        unsigned max_links = 0;
    };

    struct result
    {
        bool sound_changed; // The preset in use may have changed: apply it again
        bool save;          // Store saved() in flash
        enum { none, unpair, prefer, prefer_none, connect, disconnect } action; // To carry out now, for the device with this address
        uint8_t address[6];
    };

    class store
    {
    public:
        /// Start from the built-in presets (NUM_BUILT_IN of them; the first must be flat).
        explicit store(const factory_preset* factory);

        /// Use data read from flash. Returns false, changing nothing, if it isn't valid or from another version.
        bool load(const void* stored, size_t size);
        const data& current() const { return current_; }
        const data& saved() const { return saved_; }
        bool is_dirty() const;

        /// The Bluetooth name of the Audio Switch, "" for the built-in one. Changed and saved with the rest, but stored
        /// separately. All BLUETOOTH_NAME_SIZE bytes count.
        bool load_bluetooth_name(const char* stored, size_t size);
        const char* bluetooth_name() const { return bluetooth_name_; }
        const char* saved_bluetooth_name() const { return saved_bluetooth_name_; }

        /// How much to turn a source down, in dB: MIN_LOUDNESS..0. Changed and saved with the rest, but stored separately.
        int loudness(const uint8_t* address) const { return loudness_in(loudness_, address); }
        bool load_loudness(const void* stored, size_t size);
        const loudness_data& saved_loudness() const { return saved_loudness_; }

        /// The presets' widths. Changed and saved with the presets, but stored separately. Load them after the presets.
        bool load_widths(const void* stored, size_t size);
        const widths_data& saved_widths() const { return saved_widths_; }

        /// Whether the computer can play over USB. Changed at once, without @save, and stored separately.
        bool is_computer_on() const { return computer_on_; }
        void load_computer(bool on) { computer_on_ = on; }

        /// Carry out a command line (without the line end) and write the reply. `size` must be at least REPLY_SIZE.
        static constexpr size_t REPLY_SIZE = 8000;
        result handle(const char* line, const live_status& status, char* reply, size_t size);

        /// Preset used for a source, or without one if nullptr.
        size_t preset_for(const uint8_t* address) const;
        void set_preset_for(const uint8_t* address, size_t preset);
        /// Preset to use now: the one chosen with @use, otherwise the source's own, or flat without a source.
        size_t active_preset(const uint8_t* source) const;
        void use_for_now(size_t preset) { for_now_ = (int)preset; }
        void source_connected() { for_now_ = -1; }
        size_t num_presets() const { return current_.num_presets; }
        dsp::preset sound(size_t preset) const;
        const char* preset_name(size_t preset) const { return current_.presets[preset].name; }

    private:
        source* find(const uint8_t* address);
        static void remove(data& from, const uint8_t* address);
        static int loudness_in(const loudness_data& d, const uint8_t* address);
        static void set_loudness(loudness_data& d, const uint8_t* address, int db);
        static bool same_loudness(const loudness_data& a, const loudness_data& b);
        static preset from_factory(const factory_preset& f);
        static bool is_valid(const preset& p);
        void remove_preset(size_t index);
        void keep_active(const uint8_t* source);
        size_t write_settings(const live_status& status, char* reply, size_t size) const;

        const factory_preset* factory_;
        data current_ = { };
        data saved_ = { };
        char bluetooth_name_[BLUETOOTH_NAME_SIZE] = { };
        char saved_bluetooth_name_[BLUETOOTH_NAME_SIZE] = { };
        loudness_data loudness_ = { LOUDNESS_VERSION, { } };
        loudness_data saved_loudness_ = loudness_;
        // The device to prefer once saved. Which one is preferred now is the caller's business (device::preferred)
        enum { unchanged, a_device, no_device } new_preferred_ = unchanged;
        uint8_t new_preferred_address_[6] = { };
        bool computer_on_ = true;
        widths_data widths_ = { WIDTHS_VERSION, { } };
        widths_data saved_widths_ = widths_;
        int for_now_ = -1; // Chosen with @use, or -1. Not stored
    };
}
