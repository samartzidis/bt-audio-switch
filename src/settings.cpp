#include "settings.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

namespace settings
{
    namespace
    {
        struct range
        {
            int16_t low, high;
            bool contains(long value) const { return value >= low && value <= high; }
        };

        constexpr range TYPE = { 0, 4 };
        constexpr range FREQUENCY = { 20, 20000 };
        constexpr range GAIN = { -120, 120 };
        constexpr range Q = { 10, 1000 };
        constexpr range PERCENT = { 0, 100 };
        constexpr band NO_FILTER = { 0, 1000, 0, 100 };
        constexpr range LEVELLER[7] = { { 0, 1 }, { -600, 0 }, { 10, 200 }, { 0, 180 }, { -960, -200 }, { 1, 200 }, { 20, 3000 } };

        /// Splits the command into words and numbers
        class parser
        {
        public:
            explicit parser(const char* text) : text_(text) { }

            bool word(const char* expected)
            {
                const size_t length = strlen(expected);
                if (strncmp(text_, expected, length) != 0 || (text_[length] != ' ' && text_[length] != '\0'))
                    return false;
                text_ += length;
                return true;
            }

            bool number(long* value, range allowed)
            {
                char* end;
                *value = strtol(text_, &end, 10);
                if (end == text_ || (*end != ' ' && *end != '\0') || !allowed.contains(*value))
                    return false;
                text_ = end;
                return true;
            }

            bool address(uint8_t (&address)[6]) // 01:23:45:67:89:AB
            {
                skip_spaces();
                for (int i = 0; i < 6; i++)
                {
                    const int high = hex_digit(*text_);
                    const int low = high < 0 ? -1 : hex_digit(text_[1]);
                    const char end = low < 0 ? '\0' : text_[2];
                    if (low < 0 || (i < 5 ? end != ':' : end != ' ' && end != '\0'))
                        return false;
                    address[i] = (uint8_t)(high * 16 + low);
                    text_ += i < 5 ? 3 : 2;
                }
                return true;
            }

            /// The rest of the line, safe to put in JSON as it is
            bool name(char* name, size_t size)
            {
                skip_spaces();
                const size_t length = strlen(text_);
                if (length >= size)
                    return false;
                for (const char* c = text_; *c != '\0'; c++)
                    if (*c < ' ' || *c > '~' || *c == '"' || *c == '\\')
                        return false;
                memset(name, 0, size); // The whole field: it is compared and stored as a whole
                memcpy(name, text_, length);
                text_ += length;
                return true;
            }

            bool at_end()
            {
                skip_spaces();
                return *text_ == '\0';
            }

        private:
            void skip_spaces()
            {
                while (*text_ == ' ')
                    text_++;
            }

            static int hex_digit(char c)
            {
                if (c >= '0' && c <= '9')
                    return c - '0';
                if (c >= 'A' && c <= 'F')
                    return c - 'A' + 10;
                if (c >= 'a' && c <= 'f')
                    return c - 'a' + 10;
                return -1;
            }

            const char* text_;
        };

        /// Appends to a buffer, never past its end
        class writer
        {
        public:
            writer(char* buffer, size_t size) : buffer_(buffer), size_(size) { buffer_[0] = '\0'; }

            void add(const char* format, ...) __attribute__((format(printf, 2, 3)))
            {
                va_list args;
                va_start(args, format);
                const int length = vsnprintf(buffer_ + used_, size_ - used_, format, args);
                va_end(args);
                used_ = std::min(used_ + (size_t)std::max(length, 0), size_ - 1);
            }

            void add_address(const uint8_t* a)
            {
                add("%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
            }

            size_t used() const { return used_; }

        private:
            char* buffer_;
            size_t size_;
            size_t used_ = 0;
        };

        const device* find_paired(const live_status& status, const uint8_t* address)
        {
            for (size_t i = 0; i < status.num_devices; i++)
                if (memcmp(status.devices[i].address, address, sizeof(device::address)) == 0)
                    return &status.devices[i];
            return nullptr;
        }

        bool is_computer(const uint8_t* address)
        {
            return memcmp(address, COMPUTER, sizeof(COMPUTER)) == 0;
        }

        // The source whose preset is in use, or nullptr
        const uint8_t* heard_source(const live_status& status)
        {
            return status.usb ? COMPUTER : status.source;
        }

        bool is_name(const char* name, size_t size)
        {
            const char* const end = static_cast<const char*>(memchr(name, '\0', size));
            return end != nullptr && std::all_of(name, end, [](char c) { return c >= ' ' && c <= '~' && c != '"' && c != '\\'; });
        }
    }

    store::store(const factory_preset* factory) : factory_(factory)
    {
        current_.version = VERSION;
        current_.num_presets = NUM_BUILT_IN;
        for (size_t i = 0; i < NUM_BUILT_IN; i++)
        {
            current_.presets[i] = from_factory(factory_[i]);
            current_.presets[i].built_in = (int16_t)i;
        }
        saved_ = current_;
    }

    preset store::from_factory(const factory_preset& f)
    {
        preset result = { };
        strncpy(result.name, f.name, sizeof(result.name) - 1);
        memcpy(result.first_name, result.name, sizeof(result.first_name));
        std::fill(std::begin(result.bands), std::end(result.bands), NO_FILTER);
        const dsp::leveller_settings& l = f.leveller;
        const bool set = l.ratio >= 1; // Otherwise the preset doesn't use it: start from sensible values, switched off
        const int16_t values[7] = { l.enabled, (int16_t)lroundf(set ? l.threshold_db * 10 : -350),
                                    (int16_t)lroundf(set ? l.ratio * 10 : 30), (int16_t)lroundf(set ? l.boost_db * 10 : 100),
                                    (int16_t)lroundf(set ? l.gate_db * 10 : -650), (int16_t)lroundf(set ? l.attack_ms : 5),
                                    (int16_t)lroundf(set ? l.release_ms : 300) };
        std::copy(std::begin(values), std::end(values), result.leveller);
        for (size_t i = 0; i < NUM_SLIDERS; i++)
            result.sliders[i] = (int16_t)lroundf(f.sliders[i] * 10);
        return result;
    }

    bool store::is_valid(const preset& p)
    {
        bool ok = is_name(p.name, sizeof(p.name)) && is_name(p.first_name, sizeof(p.first_name)) &&
                  p.built_in >= 0 && p.built_in < (int)NUM_BUILT_IN;
        for (const band& b : p.bands)
            ok = ok && TYPE.contains(b.type) && FREQUENCY.contains(b.frequency_hz) && GAIN.contains(b.gain) && Q.contains(b.q);
        for (size_t i = 0; i < 7; i++)
            ok = ok && LEVELLER[i].contains(p.leveller[i]);
        for (const int16_t gain : p.sliders)
            ok = ok && GAIN.contains(gain);
        return ok;
    }

    bool store::load(const void* stored, size_t size)
    {
        static data d; // Not on the stack, which is small
        if (size != sizeof(d))
            return false;
        memcpy(&d, stored, sizeof(d));
        if (d.version != VERSION || d.num_presets < 1 || d.num_presets > MAX_PRESETS || d.default_preset >= d.num_presets)
            return false;
        if (!std::all_of(d.presets, d.presets + d.num_presets, is_valid))
            return false;
        for (const source& s : d.sources)
            if (s.used > 1 || s.preset >= d.num_presets || !is_name(s.name, sizeof(s.name)))
                return false;
        d.presets[0] = from_factory(factory_[0]); // Always flat
        std::fill(d.presets + d.num_presets, std::end(d.presets), preset{ });
        current_ = d;
        saved_ = d;
        return true;
    }

    void store::remove_preset(size_t index)
    {
        preset* const end = current_.presets + current_.num_presets;
        std::move(current_.presets + index + 1, end, current_.presets + index);
        end[-1] = { };
        uint8_t* const widths_end = widths_.percent + current_.num_presets;
        std::move(widths_.percent + index + 1, widths_end, widths_.percent + index);
        widths_end[-1] = 0;
        current_.num_presets--;
        const auto moved = [index](size_t used) { return used == index ? 0 : used > index ? used - 1 : used; };
        if (for_now_ == (int)index)
            for_now_ = -1;
        else if (for_now_ > (int)index)
            for_now_--;
        current_.default_preset = (uint16_t)moved(current_.default_preset);
        for (source& s : current_.sources)
            s.preset = (uint8_t)moved(s.preset);
    }

    bool store::is_dirty() const
    {
        return memcmp(&current_, &saved_, sizeof(data)) != 0 || // No padding: see the static_assert
               memcmp(bluetooth_name_, saved_bluetooth_name_, sizeof(bluetooth_name_)) != 0 || new_preferred_ != unchanged ||
               !same_loudness(loudness_, saved_loudness_) || memcmp(&widths_, &saved_widths_, sizeof(widths_)) != 0;
    }

    bool store::load_bluetooth_name(const char* stored, size_t size)
    {
        if (size != sizeof(bluetooth_name_) || !is_name(stored, size))
            return false;
        memcpy(bluetooth_name_, stored, size);
        memcpy(saved_bluetooth_name_, stored, size);
        return true;
    }

    bool store::load_loudness(const void* stored, size_t size)
    {
        loudness_data d;
        if (size != sizeof(d))
            return false;
        memcpy(&d, stored, sizeof(d));
        if (d.version != LOUDNESS_VERSION ||
            !std::all_of(std::begin(d.entries), std::end(d.entries), [](const auto& e) { return e.db >= MIN_LOUDNESS && e.db <= 0; }))
            return false;
        loudness_ = d;
        saved_loudness_ = d;
        return true;
    }

    bool store::load_widths(const void* stored, size_t size)
    {
        widths_data d;
        if (size != sizeof(d))
            return false;
        memcpy(&d, stored, sizeof(d));
        if (d.version != WIDTHS_VERSION || d.percent[0] != 0 ||
            !std::all_of(std::begin(d.percent), std::end(d.percent), [](uint8_t percent) { return PERCENT.contains(percent); }))
            return false;
        std::fill(d.percent + current_.num_presets, std::end(d.percent), 0);
        widths_ = d;
        saved_widths_ = d;
        return true;
    }

    int store::loudness_in(const loudness_data& d, const uint8_t* address)
    {
        for (const auto& e : d.entries)
            if (e.db != 0 && memcmp(e.address, address, sizeof(e.address)) == 0)
                return e.db;
        return 0;
    }

    void store::set_loudness(loudness_data& d, const uint8_t* address, int db)
    {
        auto* const end = std::end(d.entries);
        auto* e = std::find_if(d.entries, end, [address](const auto& each) {
            return each.db != 0 && memcmp(each.address, address, sizeof(each.address)) == 0; });
        if (db == 0) // Remove it
        {
            if (e != end)
            {
                std::move(e + 1, end, e);
                end[-1] = { };
            }
            return;
        }
        if (e == end) // Add it in front; the oldest falls out when the list is full
        {
            std::move_backward(d.entries, end - 1, end);
            e = d.entries;
            memcpy(e->address, address, sizeof(e->address));
        }
        e->db = (int8_t)db;
    }

    // In any order: a slider that passes 0 moves its entry to the front
    bool store::same_loudness(const loudness_data& a, const loudness_data& b)
    {
        for (size_t i = 0; i < NUM_LOUDNESS; i++)
            if ((a.entries[i].db != 0 && loudness_in(b, a.entries[i].address) != a.entries[i].db) ||
                (b.entries[i].db != 0 && loudness_in(a, b.entries[i].address) != b.entries[i].db))
                return false;
        return true;
    }

    source* store::find(const uint8_t* address)
    {
        for (source& s : current_.sources)
            if (s.used && memcmp(s.address, address, sizeof(s.address)) == 0)
                return &s;
        return nullptr;
    }

    void store::remove(data& from, const uint8_t* address)
    {
        source* const end = std::end(from.sources);
        source* const s = std::find_if(from.sources, end, [address](const source& each) {
            return each.used && memcmp(each.address, address, sizeof(each.address)) == 0; });
        if (s == end)
            return;
        std::move(s + 1, end, s);
        end[-1] = { };
    }

    size_t store::preset_for(const uint8_t* address) const
    {
        const source* const s = address == nullptr ? nullptr : const_cast<store*>(this)->find(address);
        return s != nullptr ? s->preset : current_.default_preset;
    }

    size_t store::active_preset(const uint8_t* source) const
    {
        return for_now_ >= 0 ? (size_t)for_now_ : source != nullptr ? preset_for(source) : 0;
    }

    // What is heard stays the same when the connected source gets another preset
    void store::keep_active(const uint8_t* source)
    {
        if (source != nullptr)
            for_now_ = (int)active_preset(source);
    }

    void store::set_preset_for(const uint8_t* address, size_t preset)
    {
        if (address == nullptr)
        {
            current_.default_preset = (uint16_t)preset;
            return;
        }
        source* s = find(address);
        if (s == nullptr) // Add it in front; the oldest falls out when the list is full
        {
            std::move_backward(std::begin(current_.sources), std::end(current_.sources) - 1, std::end(current_.sources));
            s = &current_.sources[0];
            *s = { };
            s->used = 1;
            memcpy(s->address, address, sizeof(s->address));
        }
        s->preset = (uint8_t)preset;
    }

    dsp::preset store::sound(size_t index) const
    {
        const preset& p = current_.presets[index];
        dsp::preset result = { };
        result.name = p.name;
        // Those that change nothing are left out: they would take time. The filters come first, so that they stay in place
        // when a slider passes 0
        for (const band& b : p.bands)
            if (b.type != 0 && (b.gain != 0 || b.type == 1 + (int)dsp::band_type::high_pass))
                result.bands[result.num_bands++] = { (dsp::band_type)(b.type - 1), (float)b.frequency_hz, b.gain / 10.0f, b.q / 100.0f };
        for (size_t i = 0; i < NUM_SLIDERS; i++)
            if (p.sliders[i] != 0)
                result.bands[result.num_bands++] = { SLIDERS[i].type, (float)SLIDERS[i].frequency_hz, p.sliders[i] / 10.0f, SLIDERS[i].q / 100.0f };
        // Room for what is raised, so that loud sound isn't distorted. The leveller's limiter makes room itself
        if (p.leveller[0] == 0)
            result.preamp_db = -std::ceil(dsp::highest_gain_db(result) * 10 - 0.05f) / 10;
        const int16_t* const l = p.leveller;
        result.leveller = { l[0] != 0, l[1] / 10.0f, l[2] / 10.0f, l[3] / 10.0f, l[4] / 10.0f, (float)l[5], (float)l[6] };
        result.width = widths_.percent[index] / 100.0f;
        return result;
    }

    size_t store::write_settings(const live_status& status, char* reply, size_t size) const
    {
        writer w(reply, size);
        w.add("@{\"t\":\"settings\",\"default\":%u,\"dirty\":%s,\"bluetooth_name\":\"%s\",\"sliders\":[", current_.default_preset,
              is_dirty() ? "true" : "false", bluetooth_name_[0] != '\0' ? bluetooth_name_ : status.built_in_name);
        for (size_t i = 0; i < NUM_SLIDERS; i++)
            w.add("%s%d", i == 0 ? "" : ",", SLIDERS[i].label_hz);
        w.add("],\"slider_filters\":[");
        for (size_t i = 0; i < NUM_SLIDERS; i++)
            w.add("%s[%d,%d,%d]", i == 0 ? "" : ",", (int)SLIDERS[i].type + 1, SLIDERS[i].frequency_hz, SLIDERS[i].q);
        w.add("],\"min_loudness\":%d,\"max_presets\":%u,\"computer\":%s,\"built_in\":[", MIN_LOUDNESS, (unsigned)MAX_PRESETS, computer_on_ ? "true" : "false");
        for (size_t i = 0; i < NUM_BUILT_IN; i++)
            w.add("%s\"%s\"", i == 0 ? "" : ",", factory_[i].name);
        w.add("],\"presets\":[");
        for (size_t i = 0; i < current_.num_presets; i++)
        {
            const preset& p = current_.presets[i];
            w.add("%s{\"name\":\"%s\",\"first_name\":\"%s\",\"built_in\":%d,\"width\":%d,\"bands\":[", i == 0 ? "" : ",",
                  p.name, p.first_name, p.built_in, widths_.percent[i]);
            for (size_t j = 0; j < NUM_BANDS; j++)
                w.add("%s[%d,%d,%d,%d]", j == 0 ? "" : ",", p.bands[j].type, p.bands[j].frequency_hz, p.bands[j].gain, p.bands[j].q);
            w.add("],\"leveller\":[");
            for (size_t j = 0; j < 7; j++)
                w.add("%s%d", j == 0 ? "" : ",", p.leveller[j]);
            const preset factory = from_factory(factory_[p.built_in]);
            w.add("],\"leveller_defaults\":[");
            for (size_t j = 0; j < 7; j++)
                w.add("%s%d", j == 0 ? "" : ",", factory.leveller[j]);
            w.add("],\"sliders\":[");
            for (size_t j = 0; j < NUM_SLIDERS; j++)
                w.add("%s%d", j == 0 ? "" : ",", p.sliders[j]);
            w.add("]}");
        }
        // The computer, paired devices, then others that still have a preset or label
        w.add("],\"devices\":[");
        bool first = true;
        const auto add = [&](const uint8_t* address, const source* s, const device* paired) {
            const bool preferred = paired != nullptr && (new_preferred_ == unchanged ? paired->preferred :
                new_preferred_ == a_device && memcmp(address, new_preferred_address_, sizeof(new_preferred_address_)) == 0);
            w.add("%s{\"address\":\"", first ? "" : ",");
            w.add_address(address);
            w.add("\",\"preset\":%u,\"loudness\":%d,\"label\":\"%s\",\"name\":\"%s\",\"paired\":%s,\"preferred\":%s}",
                  (unsigned)preset_for(address), loudness(address), s != nullptr ? s->name : "", paired != nullptr ? paired->name : "",
                  paired != nullptr ? "true" : "false", preferred ? "true" : "false");
            first = false;
        };
        add(COMPUTER, const_cast<store*>(this)->find(COMPUTER), nullptr);
        for (size_t i = 0; i < status.num_devices; i++)
            add(status.devices[i].address, const_cast<store*>(this)->find(status.devices[i].address), &status.devices[i]);
        for (const source& s : current_.sources)
            if (s.used && !is_computer(s.address) && find_paired(status, s.address) == nullptr)
                add(s.address, &s, nullptr);
        w.add("]}");
        return w.used();
    }

    result store::handle(const char* line, const live_status& status, char* reply, size_t size)
    {
        result r = { };
        writer w(reply, size);
        if (line[0] != '@')
        {
            w.add("@{\"t\":\"error\",\"error\":\"not a command\"}");
            return r;
        }

        parser p(line + 1);
        const range ANY_PRESET = { 0, (int16_t)(current_.num_presets - 1) };
        const range EDITABLE_PRESET = { 1, (int16_t)(current_.num_presets - 1) }; // None if there is only Flat
        long index = 0;
        uint8_t address[6];
        bool ok = false;

        if (p.word("get"))
        {
            if (p.at_end())
            {
                write_settings(status, reply, size);
                return r;
            }
        }
        else if (p.word("status"))
        {
            if (p.at_end())
            {
                w.add("@{\"t\":\"status\",\"version\":\"%s\",\"source\":\"", status.version);
                if (status.source != nullptr)
                    w.add_address(status.source);
                w.add("\",\"connecting\":\"");
                if (status.connecting != nullptr)
                    w.add_address(status.connecting);
                w.add("\",\"playing\":%s,\"usb\":%s,\"volume\":%u,\"gain\":%d,\"load\":%d,\"preset\":%u,\"devices\":%u,"
                      "\"failure\":%u,\"links\":%u,\"max_links\":%u,\"dirty\":%s}",
                      status.playing ? "true" : "false", status.usb ? "true" : "false", status.volume, status.gain, status.load,
                      (unsigned)active_preset(heard_source(status)), status.devices_revision, status.failure,
                      status.links, status.max_links, is_dirty() ? "true" : "false");
                return r;
            }
        }
        else if (p.word("use"))
        {
            ok = p.number(&index, ANY_PRESET) && p.at_end();
            if (ok)
                use_for_now((size_t)index);
        }
        else if (p.word("default"))
        {
            ok = p.number(&index, ANY_PRESET) && p.at_end();
            if (ok)
            {
                keep_active(heard_source(status));
                set_preset_for(nullptr, (size_t)index);
            }
        }
        else if (p.word("source"))
        {
            ok = p.address(address) && p.number(&index, ANY_PRESET) && p.at_end();
            if (ok)
            {
                if (status.usb && is_computer(address)) // It doesn't connect, so there is no better moment to change
                    for_now_ = -1;
                else
                    keep_active(heard_source(status));
                set_preset_for(address, (size_t)index);
            }
        }
        else if (p.word("label"))
        {
            char name[sizeof(source::name)];
            ok = p.address(address) && p.name(name, sizeof(name));
            if (ok)
            {
                if (find(address) == nullptr)
                    set_preset_for(address, current_.default_preset);
                memcpy(find(address)->name, name, sizeof(name));
            }
        }
        else if (p.word("loudness"))
        {
            long db;
            ok = p.address(address) && p.number(&db, { MIN_LOUDNESS, 0 }) && p.at_end();
            if (ok)
                set_loudness(loudness_, address, (int)db);
        }
        else if (p.word("forget"))
        {
            ok = p.address(address) && p.at_end();
            const bool known = ok && (find(address) != nullptr || loudness(address) != 0 || loudness_in(saved_loudness_, address) != 0);
            const bool paired = ok && find_paired(status, address) != nullptr;
            ok = known || paired;
            if (ok)
            {
                remove(current_, address); // Also from the saved settings: it can't be undone
                remove(saved_, address);
                set_loudness(loudness_, address, 0);
                set_loudness(saved_loudness_, address, 0);
                if (new_preferred_ == a_device && memcmp(address, new_preferred_address_, sizeof(address)) == 0)
                    new_preferred_ = unchanged;
                r.save = known;
                r.action = paired ? result::unpair : result::none;
                memcpy(r.address, address, sizeof(r.address));
            }
        }
        else if (const bool prefer = p.word("prefer"); prefer || p.word("connect"))
        {
            if (prefer && !p.at_end() && p.word("none"))
            {
                ok = p.at_end();
                if (ok)
                    new_preferred_ = std::any_of(status.devices, status.devices + status.num_devices,
                                                 [](const device& d) { return d.preferred; }) ? no_device : unchanged;
            }
            else if ((ok = p.address(address) && p.at_end() && find_paired(status, address) != nullptr))
            {
                if (prefer)
                {
                    new_preferred_ = find_paired(status, address)->preferred ? unchanged : a_device;
                    memcpy(new_preferred_address_, address, sizeof(address));
                }
                else
                {
                    r.action = result::connect;
                    memcpy(r.address, address, sizeof(r.address));
                }
            }
        }
        else if (p.word("disconnect"))
        {
            ok = p.at_end() && status.source != nullptr;
            if (ok)
                r.action = result::disconnect;
        }
        else if (p.word("computer"))
        {
            long on;
            ok = p.number(&on, { 0, 1 }) && p.at_end();
            if (ok)
                computer_on_ = on != 0;
        }
        else if (p.word("bluetooth"))
        {
            char name[BLUETOOTH_NAME_SIZE];
            ok = p.name(name, sizeof(name));
            if (ok)
                memcpy(bluetooth_name_, name, sizeof(name));
        }
        else if (p.word("slider"))
        {
            long number, gain;
            ok = p.number(&index, EDITABLE_PRESET) && p.number(&number, { 0, NUM_SLIDERS - 1 }) && p.number(&gain, GAIN) && p.at_end();
            if (ok)
                current_.presets[index].sliders[number] = (int16_t)gain;
        }
        else if (p.word("band"))
        {
            long number, type, frequency, gain, q;
            ok = p.number(&index, EDITABLE_PRESET) && p.number(&number, { 0, NUM_BANDS - 1 }) && p.number(&type, TYPE) &&
                 p.number(&frequency, FREQUENCY) && p.number(&gain, GAIN) && p.number(&q, Q) && p.at_end();
            if (ok)
                current_.presets[index].bands[number] = { (int16_t)type, (int16_t)frequency, (int16_t)gain, (int16_t)q };
        }
        else if (p.word("leveller"))
        {
            long values[7];
            ok = p.number(&index, EDITABLE_PRESET);
            for (size_t i = 0; i < 7; i++)
                ok = ok && p.number(&values[i], LEVELLER[i]);
            ok = ok && p.at_end();
            if (ok)
                std::copy(std::begin(values), std::end(values), current_.presets[index].leveller);
        }
        else if (p.word("width"))
        {
            long percent;
            ok = p.number(&index, EDITABLE_PRESET) && p.number(&percent, PERCENT) && p.at_end();
            if (ok)
                widths_.percent[index] = (uint8_t)percent;
        }
        else if (p.word("name"))
        {
            char name[sizeof(preset::name)];
            ok = p.number(&index, EDITABLE_PRESET) && !p.at_end() && p.name(name, sizeof(name));
            if (ok)
                memcpy(current_.presets[index].name, name, sizeof(name));
        }
        else if (p.word("factory"))
        {
            ok = p.number(&index, EDITABLE_PRESET) && p.at_end();
            if (ok)
            {
                preset& p = current_.presets[index];
                const preset factory = from_factory(factory_[p.built_in]);
                memcpy(p.name, p.first_name, sizeof(p.name));
                std::copy(std::begin(factory.bands), std::end(factory.bands), p.bands);
                std::copy(std::begin(factory.sliders), std::end(factory.sliders), p.sliders);
            }
        }
        else if (const bool copy = p.word("copy"); copy || p.word("add"))
        {
            char name[sizeof(preset::name)];
            ok = p.number(&index, copy ? ANY_PRESET : range{ 0, NUM_BUILT_IN - 1 }) && !p.at_end() && p.name(name, sizeof(name)) &&
                 current_.num_presets < MAX_PRESETS;
            if (ok)
            {
                widths_.percent[current_.num_presets] = copy ? widths_.percent[index] : 0;
                preset& added = current_.presets[current_.num_presets++];
                added = copy ? current_.presets[index] : from_factory(factory_[index]);
                if (!copy)
                    added.built_in = (int16_t)index;
                memcpy(added.name, name, sizeof(name));
                memcpy(added.first_name, name, sizeof(name));
            }
        }
        else if (p.word("remove"))
        {
            ok = p.number(&index, EDITABLE_PRESET) && p.at_end();
            if (ok)
                remove_preset((size_t)index);
        }
        else if (p.word("undo"))
        {
            ok = p.at_end();
            if (ok)
            {
                if (current_.num_presets != saved_.num_presets)
                    for_now_ = -1; // It may be another one now, or none
                current_ = saved_;
                memcpy(bluetooth_name_, saved_bluetooth_name_, sizeof(bluetooth_name_));
                loudness_ = saved_loudness_;
                widths_ = saved_widths_;
                new_preferred_ = unchanged;
            }
        }
        else if (p.word("save"))
        {
            ok = p.at_end();
            if (ok)
            {
                saved_ = current_;
                memcpy(saved_bluetooth_name_, bluetooth_name_, sizeof(bluetooth_name_));
                saved_loudness_ = loudness_;
                saved_widths_ = widths_;
                if (new_preferred_ == no_device)
                    r.action = result::prefer_none;
                else if (new_preferred_ == a_device && find_paired(status, new_preferred_address_) != nullptr) // Still paired
                {
                    r.action = result::prefer;
                    memcpy(r.address, new_preferred_address_, sizeof(r.address));
                }
                new_preferred_ = unchanged;
            }
            r.save = ok;
        }

        r.sound_changed = ok && !r.save && (r.action == result::none || r.action == result::unpair);
        w.add(ok ? "@{\"t\":\"ok\",\"dirty\":%s}" : "@{\"t\":\"error\",\"error\":\"bad command\",\"dirty\":%s}", is_dirty() ? "true" : "false");
        return r;
    }
}
