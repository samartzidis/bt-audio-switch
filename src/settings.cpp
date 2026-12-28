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
    // Version 4, with seven fixed presets: Flat, Dialogue, Night, Music, Custom 1, Custom 2, Custom 3
    struct preset_v4
    {
        char name[12];
        int16_t preamp;
        band bands[NUM_BANDS];
        int16_t leveller[7];
        int16_t use_sliders;
        int16_t sliders[10];
    };
    struct data_v4
    {
        uint16_t version;
        uint16_t default_preset;
        preset_v4 presets[7];
        source sources[NUM_SOURCES];
    };
    static_assert(sizeof(data_v4) == 770 && sizeof(data_v4) != sizeof(data));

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
        constexpr range VOICE = { 0, 120 };
        constexpr range PREAMP = { -240, 120 };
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
        const dsp::preset& p = f.sound;
        preset result = { };
        strncpy(result.name, p.name, sizeof(result.name) - 1);
        memcpy(result.first_name, result.name, sizeof(result.first_name));
        result.preamp = (int16_t)lroundf(p.preamp_db * 10);
        for (size_t i = 0; i < NUM_BANDS; i++)
        {
            const bool used = i < p.num_bands;
            const dsp::band& b = p.bands[i];
            result.bands[i] = used ? band{ (int16_t)((int)b.type + 1), (int16_t)b.frequency_hz, (int16_t)lroundf(b.gain_db * 10),
                                           (int16_t)lroundf(b.q * 100) }
                                   : band{ 0, 1000, 0, 100 };
        }
        const dsp::leveller_settings& l = p.leveller;
        const bool set = l.ratio >= 1; // Otherwise the preset doesn't use it: start from sensible values, switched off
        const int16_t values[7] = { l.enabled, (int16_t)lroundf(set ? l.threshold_db * 10 : -350),
                                    (int16_t)lroundf(set ? l.ratio * 10 : 30), (int16_t)lroundf(set ? l.boost_db * 10 : 100),
                                    (int16_t)lroundf(set ? l.gate_db * 10 : -650), (int16_t)lroundf(set ? l.attack_ms : 5),
                                    (int16_t)lroundf(set ? l.release_ms : 300) };
        std::copy(std::begin(values), std::end(values), result.leveller);
        result.use_sliders = f.use_sliders;
        for (size_t i = 0; i < NUM_SLIDERS; i++)
            result.sliders[i] = (int16_t)lroundf(f.sliders[i] * 10);
        result.voice = (int16_t)lroundf(p.voice_db * 10);
        return result;
    }

    bool store::is_valid(const preset& p)
    {
        bool ok = is_name(p.name, sizeof(p.name)) && is_name(p.first_name, sizeof(p.first_name)) &&
                  p.built_in >= 0 && p.built_in < (int)NUM_BUILT_IN && PREAMP.contains(p.preamp);
        for (const band& b : p.bands)
            ok = ok && TYPE.contains(b.type) && FREQUENCY.contains(b.frequency_hz) && GAIN.contains(b.gain) && Q.contains(b.q);
        for (size_t i = 0; i < 7; i++)
            ok = ok && LEVELLER[i].contains(p.leveller[i]);
        for (const int16_t gain : p.sliders)
            ok = ok && GAIN.contains(gain);
        return ok && VOICE.contains(p.voice) && (p.use_sliders == 0 || p.use_sliders == 1);
    }

    bool store::load(const void* stored, size_t size)
    {
        static data d; // Not on the stack, which is small
        if (size == sizeof(data_v4))
        {
            static data_v4 old;
            memcpy(&old, stored, sizeof(old));
            if (old.version != 4 || old.default_preset >= std::size(old.presets) ||
                !std::all_of(std::begin(old.sources), std::end(old.sources), [](const source& s) { return s.preset < std::size(old.presets); }))
                return false;
            convert(old, d);
        }
        else if (size == sizeof(d))
        {
            memcpy(&d, stored, sizeof(d));
        }
        else
        {
            return false;
        }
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

    // The custom presets are left out if they were never changed and nothing uses them
    void store::convert(const data_v4& old, data& to) const
    {
        to = { };
        to.version = VERSION;
        std::copy(std::begin(old.sources), std::end(old.sources), to.sources);
        const preset flat = from_factory(factory_[0]);
        for (size_t i = 0; i < std::size(old.presets); i++)
        {
            const preset_v4& from = old.presets[i];
            const bool custom = i >= NUM_BUILT_IN;
            preset p = custom ? flat : from_factory(factory_[i]); // For the first name
            p.built_in = custom ? 0 : (int16_t)i;
            if (custom)
                snprintf(p.first_name, sizeof(p.first_name), "Custom %u", (unsigned)(i - NUM_BUILT_IN + 1) % 10);
            memcpy(p.name, from.name, sizeof(p.name));
            p.preamp = from.preamp;
            memcpy(p.bands, from.bands, sizeof(p.bands));
            memcpy(p.leveller, from.leveller, sizeof(p.leveller));
            p.use_sliders = from.use_sliders;
            memcpy(p.sliders, from.sliders, sizeof(p.sliders));
            p.voice = 0; // It had none

            const bool in_use = old.default_preset == i ||
                std::any_of(std::begin(old.sources), std::end(old.sources), [i](const source& s) { return s.used && s.preset == i; });
            const bool changed = memcmp(p.name, p.first_name, sizeof(p.name)) != 0 || p.preamp != flat.preamp ||
                memcmp(p.bands, flat.bands, sizeof(p.bands)) != 0 || memcmp(p.leveller, flat.leveller, sizeof(p.leveller)) != 0 ||
                memcmp(p.sliders, flat.sliders, sizeof(p.sliders)) != 0;
            if (custom && !in_use && !changed)
                continue;
            if (old.default_preset == i)
                to.default_preset = to.num_presets;
            for (size_t j = 0; j < NUM_SOURCES; j++)
                if (old.sources[j].preset == i)
                    to.sources[j].preset = (uint8_t)to.num_presets;
            to.presets[to.num_presets++] = p;
        }
    }

    void store::remove_preset(size_t index)
    {
        preset* const end = current_.presets + current_.num_presets;
        std::move(current_.presets + index + 1, end, current_.presets + index);
        end[-1] = { };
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
               memcmp(bluetooth_name_, saved_bluetooth_name_, sizeof(bluetooth_name_)) != 0 || new_preferred_ != unchanged;
    }

    bool store::load_bluetooth_name(const char* stored, size_t size)
    {
        if (size != sizeof(bluetooth_name_) || !is_name(stored, size))
            return false;
        memcpy(bluetooth_name_, stored, size);
        memcpy(saved_bluetooth_name_, stored, size);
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
        result.preamp_db = p.preamp / 10.0f;
        result.voice_db = p.voice / 10.0f;
        if (p.use_sliders)
        {
            result.preamp_db = p.leveller[0] ? 0 : -room_for(p) / 10.0f; // The leveller's limiter makes room itself
            for (size_t i = 0; i < NUM_SLIDERS; i++)
                if (p.sliders[i] != 0)
                    result.bands[result.num_bands++] = { SLIDERS[i].type, (float)SLIDERS[i].frequency_hz, p.sliders[i] / 10.0f, SLIDERS[i].q / 100.0f };
        }
        for (const band& b : p.bands)
        {
            if (p.use_sliders)
                break;
            if (b.type == 0 || (b.gain == 0 && b.type != 1 + (int)dsp::band_type::high_pass)) // Changes nothing: don't spend time on it
                continue;
            result.bands[result.num_bands++] = { (dsp::band_type)(b.type - 1), (float)b.frequency_hz, b.gain / 10.0f, b.q / 100.0f };
        }
        const int16_t* const l = p.leveller;
        result.leveller = { l[0] != 0, l[1] / 10.0f, l[2] / 10.0f, l[3] / 10.0f, l[4] / 10.0f, (float)l[5], (float)l[6] };
        return result;
    }

    // The largest boost the sliders and the voice boost add up to, in tenths of a dB
    int16_t store::room_for(const preset& p)
    {
        int highest = 0;
        for (const auto& row : GAIN_OVERLAP)
        {
            int sum = p.voice * row[NUM_SLIDERS];
            for (size_t i = 0; i < NUM_SLIDERS; i++)
                sum += p.sliders[i] * row[i];
            highest = std::max(highest, (sum + 99) / 100);
        }
        return (int16_t)highest;
    }

    size_t store::write_settings(const live_status& status, char* reply, size_t size) const
    {
        writer w(reply, size);
        w.add("@{\"t\":\"settings\",\"default\":%u,\"dirty\":%s,\"bluetooth_name\":\"%s\",\"sliders\":[", current_.default_preset,
              is_dirty() ? "true" : "false", bluetooth_name_[0] != '\0' ? bluetooth_name_ : status.built_in_name);
        for (size_t i = 0; i < NUM_SLIDERS; i++)
            w.add("%s%d", i == 0 ? "" : ",", SLIDERS[i].label_hz);
        w.add("],\"overlap\":[");
        for (size_t i = 0; i <= NUM_SLIDERS; i++)
            for (size_t j = 0; j <= NUM_SLIDERS; j++)
                w.add("%s%d%s", j > 0 ? "," : i > 0 ? ",[" : "[", GAIN_OVERLAP[i][j], j == NUM_SLIDERS ? "]" : "");
        w.add("],\"max_presets\":%u,\"built_in\":[", (unsigned)MAX_PRESETS);
        for (size_t i = 0; i < NUM_BUILT_IN; i++)
            w.add("%s\"%s\"", i == 0 ? "" : ",", factory_[i].sound.name);
        w.add("],\"presets\":[");
        for (size_t i = 0; i < current_.num_presets; i++)
        {
            const preset& p = current_.presets[i];
            w.add("%s{\"name\":\"%s\",\"first_name\":\"%s\",\"built_in\":%d,\"preamp\":%d,\"bands\":[", i == 0 ? "" : ",",
                  p.name, p.first_name, p.built_in, p.preamp);
            for (size_t j = 0; j < NUM_BANDS; j++)
                w.add("%s[%d,%d,%d,%d]", j == 0 ? "" : ",", p.bands[j].type, p.bands[j].frequency_hz, p.bands[j].gain, p.bands[j].q);
            w.add("],\"leveller\":[");
            for (size_t j = 0; j < 7; j++)
                w.add("%s%d", j == 0 ? "" : ",", p.leveller[j]);
            const preset factory = from_factory(factory_[p.built_in]);
            w.add("],\"leveller_defaults\":[");
            for (size_t j = 0; j < 7; j++)
                w.add("%s%d", j == 0 ? "" : ",", factory.leveller[j]);
            w.add("],\"voice\":%d,\"mode\":%d,\"sliders\":[", p.voice, p.use_sliders);
            for (size_t j = 0; j < NUM_SLIDERS; j++)
                w.add("%s%d", j == 0 ? "" : ",", p.sliders[j]);
            w.add("]}");
        }
        // Paired devices, then others that still have a preset or label
        w.add("],\"devices\":[");
        bool first = true;
        const auto add = [&](const uint8_t* address, const source* s, const device* paired) {
            const bool preferred = paired != nullptr && (new_preferred_ == unchanged ? paired->preferred :
                new_preferred_ == a_device && memcmp(address, new_preferred_address_, sizeof(new_preferred_address_)) == 0);
            w.add("%s{\"address\":\"", first ? "" : ",");
            w.add_address(address);
            w.add("\",\"preset\":%u,\"label\":\"%s\",\"name\":\"%s\",\"paired\":%s,\"preferred\":%s}",
                  (unsigned)preset_for(address), s != nullptr ? s->name : "", paired != nullptr ? paired->name : "",
                  paired != nullptr ? "true" : "false", preferred ? "true" : "false");
            first = false;
        };
        for (size_t i = 0; i < status.num_devices; i++)
            add(status.devices[i].address, const_cast<store*>(this)->find(status.devices[i].address), &status.devices[i]);
        for (const source& s : current_.sources)
            if (s.used && find_paired(status, s.address) == nullptr)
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
                w.add("\",\"playing\":%s,\"volume\":%u,\"gain\":%d,\"load\":%d,\"preset\":%u,\"devices\":%u,\"dirty\":%s}",
                      status.playing ? "true" : "false", status.volume, status.gain, status.load,
                      (unsigned)active_preset(status.source), status.devices_revision, is_dirty() ? "true" : "false");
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
                keep_active(status.source);
                set_preset_for(nullptr, (size_t)index);
            }
        }
        else if (p.word("source"))
        {
            ok = p.address(address) && p.number(&index, ANY_PRESET) && p.at_end();
            if (ok)
            {
                keep_active(status.source);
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
        else if (p.word("forget"))
        {
            ok = p.address(address) && p.at_end();
            const bool known = ok && find(address) != nullptr, paired = ok && find_paired(status, address) != nullptr;
            ok = known || paired;
            if (ok)
            {
                remove(current_, address); // Also from the saved settings: it can't be undone
                remove(saved_, address);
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
        else if (p.word("bluetooth"))
        {
            char name[BLUETOOTH_NAME_SIZE];
            ok = p.name(name, sizeof(name));
            if (ok)
                memcpy(bluetooth_name_, name, sizeof(name));
        }
        else if (p.word("mode"))
        {
            long mode;
            ok = p.number(&index, EDITABLE_PRESET) && p.number(&mode, { 0, 1 }) && p.at_end();
            if (ok)
                current_.presets[index].use_sliders = (int16_t)mode;
        }
        else if (p.word("slider"))
        {
            long number, gain;
            ok = p.number(&index, EDITABLE_PRESET) && p.number(&number, { 0, NUM_SLIDERS - 1 }) && p.number(&gain, GAIN) && p.at_end();
            if (ok)
                current_.presets[index].sliders[number] = (int16_t)gain;
        }
        else if (p.word("voice"))
        {
            long gain;
            ok = p.number(&index, EDITABLE_PRESET) && p.number(&gain, VOICE) && p.at_end();
            if (ok)
                current_.presets[index].voice = (int16_t)gain;
        }
        else if (p.word("preamp"))
        {
            long gain;
            ok = p.number(&index, EDITABLE_PRESET) && p.number(&gain, PREAMP) && p.at_end();
            if (ok)
                current_.presets[index].preamp = (int16_t)gain;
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
                p.preamp = factory.preamp;
                std::copy(std::begin(factory.bands), std::end(factory.bands), p.bands);
                std::copy(std::begin(factory.sliders), std::end(factory.sliders), p.sliders);
                p.voice = factory.voice;
            }
        }
        else if (const bool copy = p.word("copy"); copy || p.word("add"))
        {
            char name[sizeof(preset::name)];
            ok = p.number(&index, copy ? ANY_PRESET : range{ 0, NUM_BUILT_IN - 1 }) && !p.at_end() && p.name(name, sizeof(name)) &&
                 current_.num_presets < MAX_PRESETS;
            if (ok)
            {
                preset& added = current_.presets[current_.num_presets++];
                added = copy ? current_.presets[index] : from_factory(factory_[index]);
                if (!copy)
                    added.built_in = (int16_t)index;
                if (index == 0)
                    added.use_sliders = 1; // Flat itself has none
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
