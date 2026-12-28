// Host unit tests for the settings and their commands (settings.cpp). Run with tests/run_tests.sh.

#include "settings.h"
#include "board.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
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

static const uint8_t PC[6] = { 0x40, 0xD1, 0x33, 0x0C, 0x36, 0xAD };
static const uint8_t ECHO[6] = { 0xAC, 0x41, 0x6A, 0xFA, 0x89, 0x03 };
static const settings::live_status NOBODY = { nullptr, false, 100, 0, -1, "1.0" };
static const settings::live_status PC_PLAYING = { PC, true, 100, -33, 62, "1.0" };

static settings::result g_result;

static std::string send(settings::store& s, const std::string& line, const settings::live_status& status = NOBODY)
{
    std::vector<char> reply(settings::store::REPLY_SIZE);
    g_result = s.handle(line.c_str(), status, reply.data(), reply.size());
    return reply.data();
}

static bool ok(const std::string& reply) { return reply.find("\"t\":\"ok\"") != std::string::npos; }
static bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

/// The built-in presets and an empty one at 4, saved
static settings::store with_custom()
{
    settings::store s(SOUND_PRESETS);
    CHECK(ok(send(s, "@add 0 Custom 1")) && ok(send(s, "@save")) && s.num_presets() == 5);
    return s;
}

static void test_factory_presets_survive_conversion()
{
    settings::store s(SOUND_PRESETS);
    CHECK(!s.is_dirty());
    const dsp::preset flat = s.sound(0);
    CHECK(flat.num_bands == 0 && flat.preamp_db == 0 && !flat.leveller.enabled);
    CHECK(std::string(s.preset_name(2)) == "Night" && std::string(s.preset_name(3)) == "Music" && s.num_presets() == 4);
    CHECK(s.sound(1).num_bands == 4); // Sliders
    CHECK(ok(send(s, "@mode 1 0")));
    const dsp::preset dialogue = s.sound(1);
    CHECK(std::string(dialogue.name) == "Dialogue");
    CHECK(dialogue.num_bands == 3);
    CHECK(dialogue.bands[0].type == dsp::band_type::low_shelf && dialogue.bands[0].frequency_hz == 200);
    CHECK(dialogue.bands[0].gain_db == -5 && dialogue.bands[0].q == 0.7f);
    CHECK(dialogue.leveller.enabled && dialogue.leveller.threshold_db == -35 && dialogue.leveller.ratio == 3);
    CHECK(dialogue.leveller.boost_db == 10 && dialogue.leveller.gate_db == -65);
    CHECK(dialogue.leveller.attack_ms == 5 && dialogue.leveller.release_ms == 300);
}

static void test_editing()
{
    settings::store s = with_custom();
    CHECK(ok(send(s, "@mode 4 0"))); // Custom starts with the sliders
    CHECK(ok(send(s, "@band 4 0 1 3000 35 80")));
    CHECK(g_result.sound_changed && !g_result.save);
    CHECK(s.is_dirty());
    const dsp::preset p = s.sound(4);
    CHECK(p.num_bands == 1 && p.bands[0].type == dsp::band_type::peak && p.bands[0].frequency_hz == 3000);
    CHECK(p.bands[0].gain_db == 3.5f && p.bands[0].q == 0.8f);

    CHECK(ok(send(s, "@band 4 1 4 80 0 70"))); // A high-pass has no gain but still counts...
    CHECK(s.sound(4).num_bands == 2);
    CHECK(ok(send(s, "@band 4 2 1 500 0 70"))); // ...unlike a peak of 0 dB
    CHECK(s.sound(4).num_bands == 2);
    CHECK(ok(send(s, "@preamp 4 -35")));
    CHECK(s.sound(4).preamp_db == -3.5f);
    CHECK(ok(send(s, "@leveller 4 1 -300 40 130 -600 10 500")));
    CHECK(s.sound(4).leveller.enabled && s.sound(4).leveller.ratio == 4 && s.sound(4).leveller.boost_db == 13);
    CHECK(ok(send(s, "@name 4 Night mode")));
    CHECK(std::string(s.preset_name(4)) == "Night mode");
    CHECK(ok(send(s, "@factory 4"))); // The equalizer and the name, not the leveller
    CHECK(s.sound(4).num_bands == 0 && s.sound(4).preamp_db == 0);
    CHECK(std::string(s.preset_name(4)) == "Custom 1" && s.sound(4).leveller.ratio == 4);
    CHECK(ok(send(s, "@leveller 4 0 -350 30 100 -650 5 300")) && ok(send(s, "@mode 4 1")));
    CHECK(!s.is_dirty()); // Nothing else has changed
    CHECK(ok(send(s, "@slider 1 0 60")) && ok(send(s, "@name 1 Movies")) && ok(send(s, "@factory 1")) && !s.is_dirty());

    // An added preset goes back to the built-in one it came from, with the name it was given
    CHECK(ok(send(s, "@add 1 Movies")) && ok(send(s, "@save")));
    CHECK(s.sound(5).leveller.enabled && s.sound(5).bands[0].gain_db == -5.5f);
    CHECK(ok(send(s, "@slider 5 0 60")) && ok(send(s, "@name 5 Other")) && ok(send(s, "@factory 5")) && !s.is_dirty());
    CHECK(std::string(s.preset_name(5)) == "Movies");
}

static void test_voice_boost()
{
    settings::store s = with_custom();
    CHECK(s.sound(1).voice_db == 0 && contains(send(s, "@get"), "\"voice\":0,\"mode\":1"));
    CHECK(ok(send(s, "@voice 4 60")) && g_result.sound_changed && s.is_dirty() && s.sound(4).voice_db == 6);
    CHECK(contains(send(s, "@get"), "\"voice\":60,"));
    CHECK(s.sound(4).preamp_db == -6); // Room for it, like for the sliders
    CHECK(ok(send(s, "@slider 4 3 40")) && s.sound(4).preamp_db < -8.5f && s.sound(4).preamp_db > -9.5f);
    CHECK(ok(send(s, "@leveller 4 1 -350 30 100 -650 5 300")) && s.sound(4).preamp_db == 0);
    CHECK(ok(send(s, "@mode 4 0")) && s.sound(4).voice_db == 6 && s.sound(4).num_bands == 0); // Also with the filters
    CHECK(ok(send(s, "@copy 4 Copy")) && s.sound(5).voice_db == 6);
    CHECK(ok(send(s, "@factory 4")) && s.sound(4).voice_db == 0);
    for (const char* bad : { "@voice 4 -5", "@voice 4 121", "@voice 0 10", "@voice 4", "@voice 6 10" })
        CHECK(!ok(send(s, bad)));

    CHECK(ok(send(s, "@save")));
    settings::store restarted(SOUND_PRESETS);
    CHECK(restarted.load(&s.saved(), sizeof(settings::data)) && restarted.sound(5).voice_db == 6);
    settings::data bad = s.saved();
    bad.presets[1].voice = -10;
    CHECK(!restarted.load(&bad, sizeof(bad)));
}

static void test_sliders()
{
    settings::store s = with_custom();
    CHECK(s.sound(4).num_bands == 0); // Custom starts with its sliders at 0
    CHECK(ok(send(s, "@slider 4 3 40")));
    CHECK(g_result.sound_changed);
    dsp::preset p = s.sound(4);
    CHECK(p.num_bands == 1 && p.bands[0].type == dsp::band_type::peak && p.bands[0].frequency_hz == 3000 && p.bands[0].gain_db == 4);
    CHECK(p.preamp_db == -4); // Room for the boost
    CHECK(ok(send(s, "@slider 4 2 40")));
    CHECK(s.sound(4).preamp_db < -4.7f && s.sound(4).preamp_db > -5.1f); // Neighbours add up
    CHECK(ok(send(s, "@slider 4 2 -120")) && ok(send(s, "@slider 4 3 -30")));
    CHECK(s.sound(4).preamp_db == 0); // Nothing raised
    for (int i = 0; i < 5; i++)
        CHECK(ok(send(s, "@slider 4 " + std::to_string(i) + " 120")));
    CHECK(s.sound(4).num_bands == 5 && s.sound(4).preamp_db < -12);
    CHECK(ok(send(s, "@leveller 4 1 -350 30 100 -650 5 300")));
    CHECK(s.sound(4).preamp_db == 0); // The limiter does it

    // Both sets of values are kept when switching
    CHECK(ok(send(s, "@mode 1 0")));
    const dsp::preset filters = s.sound(1);
    CHECK(ok(send(s, "@mode 1 1")));
    p = s.sound(1);
    CHECK(p.num_bands == 4 && p.bands[0].type == dsp::band_type::low_shelf && p.bands[0].gain_db == -5.5f && p.leveller.enabled);
    CHECK(ok(send(s, "@mode 1 0")));
    p = s.sound(1);
    CHECK(p.num_bands == filters.num_bands && p.bands[2].gain_db == filters.bands[2].gain_db);
    CHECK(contains(send(s, "@get"), "\"mode\":0,\"sliders\":[-55,-30,-5,40,0]"));

    // The filters of Night and Music are their sliders' filters
    for (const int preset : { 2, 3 })
    {
        const dsp::preset a = s.sound(preset);
        CHECK(ok(send(s, "@mode " + std::to_string(preset) + " 0")));
        const dsp::preset b = s.sound(preset);
        CHECK(a.num_bands == 3 && b.num_bands == 3 && a.preamp_db == b.preamp_db);
        for (int i = 0; i < 3; i++)
            CHECK(a.bands[i].type == b.bands[i].type && a.bands[i].frequency_hz == b.bands[i].frequency_hz &&
                  a.bands[i].gain_db == b.bands[i].gain_db && a.bands[i].q == b.bands[i].q);
    }
    CHECK(s.sound(2).leveller.ratio == 5 && !s.sound(3).leveller.enabled);
}

static void test_adding_and_removing()
{
    settings::store s(SOUND_PRESETS);
    CHECK(ok(send(s, "@slider 1 3 65")) && ok(send(s, "@mode 1 0")) && ok(send(s, "@copy 1 Copy")));
    CHECK(g_result.sound_changed && !g_result.save && s.is_dirty() && s.num_presets() == 5);
    CHECK(std::string(s.preset_name(4)) == "Copy" && s.current().presets[4].sliders[3] == 65 && s.current().presets[4].use_sliders == 0);
    CHECK(ok(send(s, "@preamp 4 -60")) && s.sound(4).preamp_db == -6 && s.sound(1).preamp_db == 0); // Separate from then on
    CHECK(ok(send(s, "@add 3 Music 2")) && ok(send(s, "@add 0 Empty")) && s.num_presets() == 7);
    CHECK(s.sound(5).num_bands == 3 && s.sound(6).num_bands == 0);
    CHECK(ok(send(s, "@slider 6 0 30")) && s.sound(6).num_bands == 1); // It has the sliders, unlike Flat

    // What used a removed preset goes back to Flat; the others keep theirs
    const uint8_t other[6] = { 1, 2, 3, 4, 5, 6 };
    s.set_preset_for(PC, 2);
    s.set_preset_for(ECHO, 5);
    s.set_preset_for(other, 1);
    CHECK(ok(send(s, "@default 2")) && ok(send(s, "@save")));
    CHECK(ok(send(s, "@remove 2")));
    CHECK(g_result.sound_changed && s.is_dirty() && s.num_presets() == 6);
    CHECK(s.preset_for(PC) == 0 && s.preset_for(nullptr) == 0 && s.preset_for(other) == 1);
    CHECK(s.preset_for(ECHO) == 4 && std::string(s.preset_name(4)) == "Music 2");
    CHECK(!ok(send(s, "@name 6 Gone")) && !ok(send(s, "@use 6")) && !ok(send(s, "@remove 6")));
    CHECK(ok(send(s, "@undo")) && s.num_presets() == 7 && s.preset_for(PC) == 2 && s.preset_for(ECHO) == 5 && s.preset_for(nullptr) == 2);

    // All but Flat can go, and come back
    while (s.num_presets() > 1)
        CHECK(ok(send(s, "@remove 1")));
    CHECK(!ok(send(s, "@remove 0")) && !ok(send(s, "@remove 1")) && !ok(send(s, "@slider 1 0 10")));
    CHECK(s.preset_for(PC) == 0 && s.preset_for(ECHO) == 0);
    CHECK(ok(send(s, "@save")));
    settings::store restarted(SOUND_PRESETS);
    CHECK(restarted.load(&s.saved(), sizeof(settings::data)) && restarted.num_presets() == 1 && !restarted.is_dirty());
    CHECK(ok(send(restarted, "@add 1 Dialogue")) && restarted.sound(1).leveller.enabled && restarted.sound(1).num_bands == 4);

    // Removing leaves nothing behind that would count as a change
    CHECK(ok(send(s, "@add 2 Night")) && ok(send(s, "@remove 1")) && !s.is_dirty());

    for (size_t i = 1; i < settings::MAX_PRESETS; i++)
        CHECK(ok(send(s, "@add 1 Dialogue")));
    CHECK(s.num_presets() == settings::MAX_PRESETS);
    CHECK(!ok(send(s, "@add 1 One more")) && !ok(send(s, "@copy 1 One more")) && s.num_presets() == settings::MAX_PRESETS);
    CHECK(ok(send(s, "@default 9")) && ok(send(s, "@remove 9")) && s.preset_for(nullptr) == 0);
}

static void test_settings_from_version_4()
{
    // As version 4 stored them: seven presets of 82 bytes, without a count, first names and where they came from
    const settings::store defaults = with_custom();
    for (const int variant : { 0, 1, 2 }) // Custom presets: untouched; some changed or used; one is the default
    {
        settings::store old = with_custom();
        send(old, "@slider 1 3 65");
        send(old, "@name 2 Late");
        std::vector<uint8_t> stored;
        const auto add = [&stored](const void* from, size_t size) {
            stored.insert(stored.end(), static_cast<const uint8_t*>(from), static_cast<const uint8_t*>(from) + size);
        };
        const uint16_t head[2] = { 4, (uint16_t)(variant == 2 ? 6 : 3) };
        add(head, sizeof(head));
        for (int i = 0; i < 7; i++)
        {
            settings::preset p = old.current().presets[i < 4 ? i : 4];
            if (i >= 4)
                p.name[7] = (char)('1' + i - 4);
            if (variant == 1 && i == 6)
                p.sliders[0] = -40;
            add(p.name, 12);
            add(&p.preamp, sizeof(p) - offsetof(settings::preset, preamp)); // The voice boost was a spare slider: 0
        }
        settings::source sources[8] = { };
        sources[0] = { { 0x40, 0xD1, 0x33, 0x0C, 0x36, 0xAD }, 1, 1, "PC" };
        sources[1] = { { 0xAC, 0x41, 0x6A, 0xFA, 0x89, 0x03 }, 1, (uint8_t)(variant == 1 ? 6 : 0), "Echo" };
        sources[2] = { { 1, 2, 3, 4, 5, 6 }, 1, (uint8_t)(variant == 1 ? 5 : 3), "TV" };
        add(sources, sizeof(sources));
        CHECK(stored.size() == 770);

        settings::store s(SOUND_PRESETS);
        CHECK(s.load(stored.data(), stored.size()));
        CHECK(!s.is_dirty());
        CHECK(s.num_presets() == (variant == 0 ? 4 : variant == 1 ? 6 : 5));
        CHECK(s.preset_for(PC) == 1 && s.sound(1).bands[3].gain_db == 6.5f && s.sound(1).leveller.enabled);
        CHECK(std::string(s.preset_name(1)) == "Dialogue" && std::string(s.preset_name(2)) == "Late" && std::string(s.preset_name(3)) == "Music");
        CHECK(contains(send(s, "@get"), "\"label\":\"TV\""));
        CHECK(s.preset_for(sources[2].address) == (variant == 1 ? 4 : 3) && s.preset_for(ECHO) == (variant == 1 ? 5 : 0));
        if (variant == 1)
            CHECK(std::string(s.preset_name(4)) == "Custom 2" && std::string(s.preset_name(5)) == "Custom 3" && s.sound(5).num_bands == 1);
        const uint8_t unknown[6] = { };
        CHECK(s.preset_for(unknown) == (variant == 2 ? 4 : 3));
        if (variant == 2)
            CHECK(std::string(s.preset_name(4)) == "Custom 3");
        CHECK(ok(send(s, "@factory 2")) && std::string(s.preset_name(2)) == "Night"); // The first names are known again
        CHECK(ok(send(s, "@factory 1")) && std::memcmp(&s.current().presets[1], &defaults.current().presets[1], sizeof(settings::preset)) == 0);

        for (const size_t at : { size_t(0), size_t(2), size_t(4 + 7 * 82 + 7), size_t(4 + 82 + 14) }) // Version, default, a source's preset, a filter type
        {
            std::vector<uint8_t> bad = stored;
            bad[at] = 7;
            CHECK(!settings::store(SOUND_PRESETS).load(bad.data(), bad.size()));
        }
    }
}

static void test_bad_commands_change_nothing()
{
    settings::store s(SOUND_PRESETS);
    const settings::data before = s.current();
    for (const char* line : { "", "get", "@", "@nothing", "@getx", "@get 1", "@status 1", "@use", "@use 4", "@use -1", "@use 1x", "@use 1 2",
             "@band 0 0 1 1000 10 100", "@band 1 4 1 1000 10 100", "@band 1 0 5 1000 10 100", "@band 1 0 1 19 10 100",
             "@band 1 0 1 20001 10 100", "@band 1 0 1 1000 121 100", "@band 1 0 1 1000 10 9", "@band 1 0 1 1000 10",
             "@band 1 0 1 1000 10 100 1", "@band 1 0 1 99999999999999999999 10 100", "@preamp 1 121", "@preamp 0 0",
             "@mode 0 1", "@mode 1 2", "@mode 1", "@slider 0 0 10", "@slider 1 5 10", "@slider 1 0 121", "@slider 1 0",
             "@leveller 1 2 -350 30 100 -650 5 300", "@leveller 1 1 -350 30 181 -650 5 300", "@leveller 1 1 -350 30 100 -650 5",
             "@prefer 40:D1:33:0C:36:AD", "@prefer", "@prefer none x", "@prefer nonex", "@connect none", "@connect 40:D1:33:0C:36:AD", "@connect", "@disconnect", "@name 1", "@name 1 A name too long", "@name 1 a\"b", "@name 1 a\\b", "@name 0 Flat2", "@factory 0", "@factory 4", "@remove 0", "@remove 4", "@remove", "@remove 1 2", "@add 4 Name", "@add 1", "@add 1 A name too long", "@add -1 Name", "@copy 4 Name", "@copy 1", "@copy 1 a\"b", "@save now",
             "@source 40:D1:33:0C:36 1", "@source 40:D1:33:0C:36:AG 1", "@source 40:D1:33:0C:36:AD 4", "@source 40:D1:33:0C:36:AD:01 1",
             "@forget 40:D1:33:0C:36:AD", "@label 40:D1:33:0C:36:AD sixteen letters!", "@label 4" })
    {
        const std::string reply = send(s, line);
        CHECK(contains(reply, "\"t\":\"error\""));
        CHECK(!g_result.sound_changed && !g_result.save);
        CHECK(std::memcmp(&before, &s.current(), sizeof(before)) == 0);
    }
}

static void test_each_source_has_its_preset()
{
    settings::store s(SOUND_PRESETS);
    CHECK(s.preset_for(PC) == 0);
    CHECK(ok(send(s, "@source 40:D1:33:0C:36:AD 2")));
    CHECK(s.preset_for(PC) == 2 && s.preset_for(ECHO) == 0 && s.preset_for(nullptr) == 0);
    CHECK(ok(send(s, "@default 1")));
    CHECK(s.preset_for(PC) == 2 && s.preset_for(ECHO) == 1);
    CHECK(ok(send(s, "@source ac:41:6a:fa:89:03 0")));
    CHECK(s.preset_for(ECHO) == 0);
    CHECK(ok(send(s, "@label AC:41:6A:FA:89:03 Echo Dot")));
    CHECK(contains(send(s, "@get"), "{\"address\":\"AC:41:6A:FA:89:03\",\"preset\":0,\"label\":\"Echo Dot\",\"name\":\"\",\"paired\":false,\"preferred\":false}"));
    CHECK(ok(send(s, "@forget 40:D1:33:0C:36:AD")));
    CHECK(s.preset_for(PC) == 1 && s.preset_for(ECHO) == 0);

    for (int i = 0; i < 8; i++) // Full: the oldest goes
    {
        const uint8_t other[6] = { 1, 2, 3, 4, 5, (uint8_t)i };
        s.set_preset_for(other, 3);
    }
    CHECK(s.preset_for(ECHO) == 1);
    const uint8_t first[6] = { 1, 2, 3, 4, 5, 0 };
    CHECK(s.preset_for(first) == 3);
}

static void test_listening_to_a_preset_for_now()
{
    settings::store s(SOUND_PRESETS);
    CHECK(ok(send(s, "@source 40:D1:33:0C:36:AD 1")) && ok(send(s, "@default 3")) && ok(send(s, "@save")));
    CHECK(s.active_preset(PC) == 1 && s.active_preset(ECHO) == 3 && s.active_preset(nullptr) == 0);

    // Heard at once, but no device's preset changes, with or without a source
    CHECK(ok(send(s, "@use 2", PC_PLAYING)) && g_result.sound_changed && !g_result.save);
    CHECK(s.active_preset(PC) == 2 && s.preset_for(PC) == 1 && s.preset_for(nullptr) == 3 && !s.is_dirty());
    CHECK(contains(send(s, "@status", PC_PLAYING), "\"preset\":2,"));
    CHECK(ok(send(s, "@use 1", NOBODY)) && s.active_preset(nullptr) == 1 && s.preset_for(nullptr) == 3 && !s.is_dirty());
    s.source_connected();
    CHECK(s.active_preset(PC) == 1 && s.active_preset(nullptr) == 0);

    // Another preset for the connected source, or for new ones, is used from the next connection on
    CHECK(ok(send(s, "@source 40:D1:33:0C:36:AD 3", PC_PLAYING)) && s.active_preset(PC) == 1 && s.preset_for(PC) == 3);
    s.source_connected();
    CHECK(s.active_preset(PC) == 3);
    CHECK(ok(send(s, "@use 2", PC_PLAYING)) && ok(send(s, "@source 40:D1:33:0C:36:AD 0", PC_PLAYING)) && s.active_preset(PC) == 2);
    s.source_connected();
    settings::live_status echo_playing = PC_PLAYING; // Without a preset of its own: uses the one for new sources
    echo_playing.source = ECHO;
    CHECK(ok(send(s, "@default 0", echo_playing)) && s.active_preset(ECHO) == 3 && s.preset_for(ECHO) == 0);
    s.source_connected();
    CHECK(ok(send(s, "@source 40:D1:33:0C:36:AD 3", NOBODY)) && s.active_preset(nullptr) == 0);

    // It follows its preset when others are removed
    send(s, "@use 2", PC_PLAYING);
    CHECK(ok(send(s, "@remove 1", PC_PLAYING)) && s.active_preset(PC) == 1 && std::string(s.preset_name(1)) == "Night" && s.preset_for(PC) == 2);
    CHECK(ok(send(s, "@remove 1", PC_PLAYING)) && s.active_preset(PC) == 1 && std::string(s.preset_name(1)) == "Music"); // Its own again
    send(s, "@use 0", PC_PLAYING);
    CHECK(ok(send(s, "@undo", PC_PLAYING)) && s.active_preset(PC) == 1 && !s.is_dirty());
    CHECK(ok(send(s, "@use 2", PC_PLAYING)) && ok(send(s, "@preamp 2 -10")) && ok(send(s, "@undo", PC_PLAYING)) && s.active_preset(PC) == 2);
}

static void test_save_undo_and_load()
{
    settings::store s(SOUND_PRESETS);
    send(s, "@source 40:D1:33:0C:36:AD 2");
    send(s, "@mode 1 0");
    send(s, "@preamp 1 -60");
    CHECK(ok(send(s, "@save")));
    CHECK(g_result.save && !s.is_dirty());
    const settings::data stored = s.current();

    send(s, "@preamp 1 0");
    CHECK(s.is_dirty());
    CHECK(ok(send(s, "@undo")));
    CHECK(g_result.sound_changed && !s.is_dirty() && s.sound(1).preamp_db == -6);

    settings::store restarted(SOUND_PRESETS);
    CHECK(restarted.load(&stored, sizeof(stored)));
    CHECK(!restarted.is_dirty() && restarted.preset_for(PC) == 2 && restarted.sound(1).preamp_db == -6);

    // Damaged or from another version: keep the built-in settings
    settings::store fresh(SOUND_PRESETS);
    settings::data bad = stored;
    CHECK(!fresh.load(&bad, sizeof(bad) - 1));
    bad.version++;
    CHECK(!fresh.load(&bad, sizeof(bad)));
    bad = stored;
    bad.presets[1].bands[0].frequency_hz = 0;
    CHECK(!fresh.load(&bad, sizeof(bad)));
    bad = stored;
    std::memset(bad.presets[2].name, 'x', sizeof(bad.presets[2].name));
    CHECK(!fresh.load(&bad, sizeof(bad)));
    bad = stored;
    bad.sources[0].preset = 4;
    CHECK(!fresh.load(&bad, sizeof(bad)));
    bad = stored;
    bad.presets[1].built_in = 4;
    CHECK(!fresh.load(&bad, sizeof(bad)));
    for (const uint16_t count : { 0, 11 })
    {
        bad = stored;
        bad.num_presets = count;
        CHECK(!fresh.load(&bad, sizeof(bad)));
    }
    CHECK(!fresh.is_dirty() && fresh.preset_for(PC) == 0);

    bad = stored;
    bad.presets[0].preamp = 50; // Flat stays flat
    CHECK(fresh.load(&bad, sizeof(bad)) && fresh.sound(0).preamp_db == 0);
}

static void test_paired_devices()
{
    settings::store s(SOUND_PRESETS);
    const settings::device devices[2] = { { { 0x40, 0xD1, 0x33, 0x0C, 0x36, 0xAD }, "WORKPC", false },
                                          { { 0xAC, 0x41, 0x6A, 0xFA, 0x89, 0x03 }, "", true } };
    settings::live_status status = NOBODY;
    status.devices = devices;
    status.num_devices = 2;
    status.devices_revision = 5;
    send(s, "@default 3");
    send(s, "@source 40:D1:33:0C:36:AD 1");
    send(s, "@label 40:D1:33:0C:36:AD PC");
    send(s, "@source 01:02:03:04:05:06 2");
    CHECK(contains(send(s, "@get", status), "\"devices\":["
        "{\"address\":\"40:D1:33:0C:36:AD\",\"preset\":1,\"label\":\"PC\",\"name\":\"WORKPC\",\"paired\":true,\"preferred\":false},"
        "{\"address\":\"AC:41:6A:FA:89:03\",\"preset\":3,\"label\":\"\",\"name\":\"\",\"paired\":true,\"preferred\":true},"
        "{\"address\":\"01:02:03:04:05:06\",\"preset\":2,\"label\":\"\",\"name\":\"\",\"paired\":false,\"preferred\":false}]"));
    CHECK(contains(send(s, "@status", status), "\"devices\":5"));
    send(s, "@save");

    CHECK(ok(send(s, "@prefer 40:D1:33:0C:36:AD", status)));
    CHECK(g_result.action == settings::result::none && !g_result.save && s.is_dirty()); // Waits for @save, but is shown
    const std::string pc_preferred = "\"name\":\"WORKPC\",\"paired\":true,\"preferred\":true}";
    const std::string echo_preferred = "\"name\":\"\",\"paired\":true,\"preferred\":true}";
    CHECK(contains(send(s, "@get", status), pc_preferred) && !contains(send(s, "@get", status), echo_preferred));
    CHECK(ok(send(s, "@undo", status)) && !s.is_dirty() && contains(send(s, "@get", status), echo_preferred));
    CHECK(ok(send(s, "@prefer 40:D1:33:0C:36:AD", status)) && ok(send(s, "@prefer AC:41:6A:FA:89:03", status)) && !s.is_dirty());
    send(s, "@prefer 40:D1:33:0C:36:AD", status);
    CHECK(ok(send(s, "@save", status)) && g_result.save && !s.is_dirty());
    CHECK(g_result.action == settings::result::prefer && std::memcmp(g_result.address, PC, 6) == 0);
    CHECK(ok(send(s, "@save", status)) && g_result.action == settings::result::none); // Only once
    send(s, "@prefer 40:D1:33:0C:36:AD", status); // Unpaired before it is saved
    CHECK(ok(send(s, "@save", NOBODY)) && g_result.action == settings::result::none && !s.is_dirty());
    send(s, "@prefer 40:D1:33:0C:36:AD", status);
    CHECK(ok(send(s, "@label 40:D1:33:0C:36:AD PC", status)) && s.is_dirty());
    send(s, "@undo", status);
    CHECK(ok(send(s, "@connect AC:41:6A:FA:89:03", status)));
    CHECK(g_result.action == settings::result::connect && std::memcmp(g_result.address, ECHO, 6) == 0);
    CHECK(!g_result.save && !g_result.sound_changed && !s.is_dirty());
    status.connecting = ECHO;
    CHECK(contains(send(s, "@status", status), "\"source\":\"\",\"connecting\":\"AC:41:6A:FA:89:03\""));
    CHECK(!ok(send(s, "@connect 01:02:03:04:05:06", status)));
    CHECK(ok(send(s, "@disconnect", PC_PLAYING)) && g_result.action == settings::result::disconnect && !g_result.sound_changed);
    CHECK(ok(send(s, "@prefer none", status)) && g_result.action == settings::result::none && s.is_dirty());
    CHECK(!contains(send(s, "@get", status), "\"preferred\":true"));
    CHECK(ok(send(s, "@save", status)) && g_result.save && g_result.action == settings::result::prefer_none && !s.is_dirty());
    CHECK(ok(send(s, "@prefer none")) && !s.is_dirty()); // There is none already
    CHECK(!ok(send(s, "@prefer 01:02:03:04:05:06", status))); // Not paired
    CHECK(g_result.action == settings::result::none);

    // Forgetting is for good, and saves nothing else
    send(s, "@prefer 40:D1:33:0C:36:AD", status);
    CHECK(s.is_dirty());
    send(s, "@preamp 1 -60");
    CHECK(ok(send(s, "@forget 40:D1:33:0C:36:AD", status)));
    CHECK(g_result.action == settings::result::unpair && g_result.save && std::memcmp(g_result.address, PC, 6) == 0);
    CHECK(s.is_dirty() && s.saved().presets[1].preamp == 0 && s.current().presets[1].preamp == -60);
    CHECK(ok(send(s, "@undo")) && s.preset_for(PC) == 3 && !s.is_dirty());
    CHECK(ok(send(s, "@forget AC:41:6A:FA:89:03", status))); // Paired, without settings of its own
    CHECK(g_result.action == settings::result::unpair && !g_result.save);
    CHECK(ok(send(s, "@forget 01:02:03:04:05:06", status))); // Settings only
    CHECK(g_result.action == settings::result::none && g_result.save && !s.is_dirty());
}

static void test_bluetooth_name()
{
    settings::store s(SOUND_PRESETS);
    settings::live_status status = NOBODY;
    status.built_in_name = "Audio Switch";
    const auto shown = [&](const char* name) { return contains(send(s, "@get", status), "\"bluetooth_name\":\"" + std::string(name) + "\","); };
    CHECK(shown("Audio Switch") && s.bluetooth_name()[0] == '\0');

    // Changed, undone and saved like the other settings
    CHECK(ok(send(s, "@bluetooth Living room")) && !g_result.save && s.is_dirty() && shown("Living room"));
    CHECK(s.saved_bluetooth_name()[0] == '\0');
    CHECK(ok(send(s, "@undo")) && !s.is_dirty() && shown("Audio Switch"));
    CHECK(ok(send(s, "@bluetooth Living room")) && ok(send(s, "@save")) && g_result.save && !s.is_dirty());
    CHECK(std::string(s.saved_bluetooth_name()) == "Living room");
    CHECK(ok(send(s, "@bluetooth Den")) && ok(send(s, "@bluetooth Living room")) && !s.is_dirty()); // Nothing left of the shorter one
    CHECK(ok(send(s, "@bluetooth")) && s.is_dirty() && shown("Audio Switch") && std::string(s.saved_bluetooth_name()) == "Living room");

    send(s, "@undo");
    for (const std::string& bad : { std::string(25, 'x'), std::string("a\"b"), std::string("a\\b"), std::string("caf\xC3\xA9") })
        CHECK(!ok(send(s, "@bluetooth " + bad)) && !s.is_dirty());
    CHECK(ok(send(s, "@bluetooth " + std::string(24, 'x'))) && shown(std::string(24, 'x').c_str()));

    settings::store restarted(SOUND_PRESETS);
    char stored[settings::BLUETOOTH_NAME_SIZE] = "Kitchen";
    CHECK(!restarted.load_bluetooth_name(stored, 10));
    CHECK(restarted.load_bluetooth_name(stored, sizeof(stored)) && !restarted.is_dirty() && std::string(restarted.bluetooth_name()) == "Kitchen");
    std::memset(stored, 'x', sizeof(stored)); // No end
    CHECK(!restarted.load_bluetooth_name(stored, sizeof(stored)) && std::string(restarted.bluetooth_name()) == "Kitchen");
}

static void test_replies()
{
    settings::store s(SOUND_PRESETS);
    CHECK(send(s, "@status", PC_PLAYING) == "@{\"t\":\"status\",\"version\":\"1.0\",\"source\":\"40:D1:33:0C:36:AD\",\"connecting\":\"\",\"playing\":true,"
                                            "\"volume\":100,\"gain\":-33,\"load\":62,\"preset\":0,\"devices\":0,\"dirty\":false}");
    CHECK(contains(send(s, "@status"), "\"source\":\"\""));

    // The leveller's built-in values are sent along, also when it has been changed
    CHECK(ok(send(s, "@leveller 2 1 -300 20 50 -600 10 500")));
    CHECK(contains(send(s, "@get"), "\"leveller\":[1,-300,20,50,-600,10,500],\"leveller_defaults\":[1,-350,50,120,-650,5,300]"));

    CHECK(contains(send(s, "@get"), "\"max_presets\":10,\"built_in\":[\"Flat\",\"Dialogue\",\"Night\",\"Music\"],\"presets\":[{\"name\":\"Flat\""));
    CHECK(contains(send(s, "@get"), "{\"name\":\"Night\",\"first_name\":\"Night\",\"built_in\":2,"));

    // The longest possible reply fits
    while (s.num_presets() < settings::MAX_PRESETS)
        CHECK(ok(send(s, "@add 2 11 letters!")));
    for (int i = 0; i < 8; i++)
    {
        const std::string address = "FF:FF:FF:FF:FF:F" + std::to_string(i);
        CHECK(ok(send(s, "@label " + address + " fifteen letters")));
    }
    for (size_t i = 1; i < settings::MAX_PRESETS; i++)
    {
        const std::string n = std::to_string(i);
        CHECK(ok(send(s, "@name " + n + " 11 letters!")));
        CHECK(ok(send(s, "@preamp " + n + " -240")));
        CHECK(ok(send(s, "@leveller " + n + " 1 -600 200 180 -960 200 3000")));
        for (int i2 = 0; i2 < 5; i2++)
            CHECK(ok(send(s, "@slider " + n + " " + std::to_string(i2) + " -120")));
        for (int b = 0; b < 4; b++)
            CHECK(ok(send(s, "@band " + n + " " + std::to_string(b) + " 1 20000 -120 1000")));
    }
    std::vector<settings::device> devices(16);
    for (uint8_t i = 0; i < 16; i++)
        devices[i] = { { 1, 2, 3, 4, 5, i }, "thirty-one letters and symbols!", i == 0 };
    settings::live_status status = NOBODY;
    status.devices = devices.data();
    status.num_devices = devices.size();
    const std::string reply = send(s, "@get", status);
    std::printf("settings: longest reply %u of %u bytes\n", (unsigned)reply.size(), (unsigned)settings::store::REPLY_SIZE);
    CHECK(reply.size() < settings::store::REPLY_SIZE - 200);
    CHECK(reply.substr(reply.size() - 3) == "}]}");
}

int main()
{
    test_factory_presets_survive_conversion();
    test_editing();
    test_sliders();
    test_voice_boost();
    test_adding_and_removing();
    test_settings_from_version_4();
    test_bad_commands_change_nothing();
    test_each_source_has_its_preset();
    test_listening_to_a_preset_for_now();
    test_save_undo_and_load();
    test_paired_devices();
    test_bluetooth_name();
    test_replies();

    std::printf("settings: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
