// Host unit tests for the settings and their commands (settings.cpp). Run with tests/run_tests.sh.

#include "settings.h"
#include "board.h"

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

static void test_built_in_presets()
{
    settings::store s(SOUND_PRESETS);
    CHECK(!s.is_dirty());
    const dsp::preset flat = s.sound(0);
    CHECK(flat.num_bands == 0 && flat.preamp_db == 0 && !flat.leveller.enabled);
    CHECK(std::string(s.preset_name(2)) == "Night" && std::string(s.preset_name(3)) == "Music" && s.num_presets() == 4);
    const dsp::preset dialogue = s.sound(1);
    CHECK(std::string(dialogue.name) == "Dialogue" && dialogue.num_bands == 4 && dialogue.preamp_db == 0);
    CHECK(dialogue.bands[0].type == dsp::band_type::low_shelf && dialogue.bands[0].gain_db == -5.5f && dialogue.bands[3].gain_db == 4);
    CHECK(dialogue.leveller.enabled && dialogue.leveller.threshold_db == -35 && dialogue.leveller.ratio == 3);
    CHECK(dialogue.leveller.boost_db == 10 && dialogue.leveller.gate_db == -65);
    CHECK(dialogue.leveller.attack_ms == 5 && dialogue.leveller.release_ms == 300);
    CHECK(s.sound(2).leveller.ratio == 5 && !s.sound(3).leveller.enabled);
    CHECK(s.sound(3).num_bands == 3 && s.sound(3).preamp_db < -3 && s.sound(3).preamp_db > -4); // No leveller: room for the bass
}

static void test_editing()
{
    settings::store s = with_custom();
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
    CHECK(s.sound(4).preamp_db == -3.5f); // Room for the peak
    CHECK(ok(send(s, "@leveller 4 1 -300 40 130 -600 10 500")));
    CHECK(s.sound(4).leveller.enabled && s.sound(4).leveller.ratio == 4 && s.sound(4).leveller.boost_db == 13);
    CHECK(ok(send(s, "@name 4 Night mode")));
    CHECK(std::string(s.preset_name(4)) == "Night mode");
    CHECK(ok(send(s, "@factory 4"))); // The equalizer and the name, not the leveller
    CHECK(s.sound(4).num_bands == 0 && s.sound(4).preamp_db == 0);
    CHECK(std::string(s.preset_name(4)) == "Custom 1" && s.sound(4).leveller.ratio == 4);
    CHECK(ok(send(s, "@leveller 4 0 -350 30 100 -650 5 300")));
    CHECK(!s.is_dirty()); // Nothing else has changed
    CHECK(ok(send(s, "@slider 1 0 60")) && ok(send(s, "@name 1 Movies")) && ok(send(s, "@factory 1")) && !s.is_dirty());

    // An added preset goes back to the built-in one it came from, with the name it was given
    CHECK(ok(send(s, "@add 1 Movies")) && ok(send(s, "@save")));
    CHECK(s.sound(5).leveller.enabled && s.sound(5).bands[0].gain_db == -5.5f);
    CHECK(ok(send(s, "@slider 5 0 60")) && ok(send(s, "@name 5 Other")) && ok(send(s, "@factory 5")) && !s.is_dirty());
    CHECK(std::string(s.preset_name(5)) == "Movies");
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

    CHECK(contains(send(s, "@get"), "\"sliders\":[-55,-30,-5,40,0]"));
}

static void test_filters_add_to_the_sliders()
{
    settings::store s = with_custom();
    CHECK(ok(send(s, "@slider 4 1 -40")) && ok(send(s, "@slider 4 3 50")) && ok(send(s, "@band 4 2 1 3000 40 70")));
    const dsp::preset p = s.sound(4);
    CHECK(p.num_bands == 3 && p.bands[0].gain_db == 4 && p.bands[1].gain_db == -4 && p.bands[2].gain_db == 5); // Filters first
    CHECK(p.preamp_db < -8.5f && p.preamp_db >= -9); // They add up
    CHECK(ok(send(s, "@slider 4 3 0")) && s.sound(4).bands[0].gain_db == 4 && s.sound(4).num_bands == 2);

    // All of them at once
    for (int i = 0; i < 5; i++)
        CHECK(ok(send(s, "@slider 4 " + std::to_string(i) + " 120")));
    for (int i = 0; i < 4; i++)
        CHECK(ok(send(s, "@band 4 " + std::to_string(i) + " 4 80 0 70")));
    CHECK(s.sound(4).num_bands == 9 && s.sound(4).num_bands <= dsp::MAX_BANDS);
    CHECK(ok(send(s, "@factory 4")) && s.sound(4).num_bands == 0);
}

static void test_adding_and_removing()
{
    settings::store s(SOUND_PRESETS);
    CHECK(ok(send(s, "@slider 1 3 65")) && ok(send(s, "@copy 1 Copy")));
    CHECK(g_result.sound_changed && !g_result.save && s.is_dirty() && s.num_presets() == 5);
    CHECK(std::string(s.preset_name(4)) == "Copy" && s.current().presets[4].sliders[3] == 65);
    CHECK(ok(send(s, "@slider 4 3 20")) && s.sound(4).bands[3].gain_db == 2 && s.sound(1).bands[3].gain_db == 6.5f); // Separate from then on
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

static void test_bad_commands_change_nothing()
{
    settings::store s(SOUND_PRESETS);
    const settings::data before = s.current();
    for (const char* line : { "", "get", "@", "@nothing", "@getx", "@get 1", "@status 1", "@use", "@use 4", "@use -1", "@use 1x", "@use 1 2",
             "@band 0 0 1 1000 10 100", "@band 1 4 1 1000 10 100", "@band 1 0 5 1000 10 100", "@band 1 0 1 19 10 100",
             "@band 1 0 1 20001 10 100", "@band 1 0 1 1000 121 100", "@band 1 0 1 1000 10 9", "@band 1 0 1 1000 10",
             "@band 1 0 1 1000 10 100 1", "@band 1 0 1 99999999999999999999 10 100", "@preamp 1 0",
             "@mode 1 0", "@slider 0 0 10", "@slider 1 5 10", "@slider 1 0 121", "@slider 1 0",
             "@leveller 1 2 -350 30 100 -650 5 300", "@leveller 1 1 -350 30 181 -650 5 300", "@leveller 1 1 -350 30 100 -650 5",
             "@prefer 40:D1:33:0C:36:AD", "@prefer", "@prefer none x", "@prefer nonex", "@connect none", "@connect 40:D1:33:0C:36:AD", "@connect", "@disconnect", "@name 1", "@name 1 A name too long", "@name 1 a\"b", "@name 1 a\\b", "@name 0 Flat2", "@factory 0", "@factory 4", "@remove 0", "@remove 4", "@remove", "@remove 1 2", "@add 4 Name", "@add 1", "@add 1 A name too long", "@add -1 Name", "@copy 4 Name", "@copy 1", "@copy 1 a\"b", "@save now",
             "@source 40:D1:33:0C:36 1", "@source 40:D1:33:0C:36:AG 1", "@source 40:D1:33:0C:36:AD 4", "@source 40:D1:33:0C:36:AD:01 1",
             "@forget 40:D1:33:0C:36:AD", "@label 40:D1:33:0C:36:AD sixteen letters!", "@label 4",
             "@loudness 40:D1:33:0C:36:AD", "@loudness 40:D1:33:0C:36:AD 1", "@loudness 40:D1:33:0C:36:AD -25", "@loudness 40:D1:33:0C:36:AD -3 4", "@loudness -3" })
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
    CHECK(contains(send(s, "@get"), "{\"address\":\"AC:41:6A:FA:89:03\",\"preset\":0,\"loudness\":0,\"label\":\"Echo Dot\",\"name\":\"\",\"paired\":false,\"preferred\":false}"));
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
    CHECK(ok(send(s, "@use 2", PC_PLAYING)) && ok(send(s, "@slider 2 0 10")) && ok(send(s, "@undo", PC_PLAYING)) && s.active_preset(PC) == 2);
}

static void test_save_undo_and_load()
{
    settings::store s(SOUND_PRESETS);
    send(s, "@source 40:D1:33:0C:36:AD 2");
    send(s, "@slider 1 0 60");
    CHECK(ok(send(s, "@save")));
    CHECK(g_result.save && !s.is_dirty());
    const settings::data stored = s.current();

    send(s, "@slider 1 0 0");
    CHECK(s.is_dirty());
    CHECK(ok(send(s, "@undo")));
    CHECK(g_result.sound_changed && !s.is_dirty() && s.sound(1).bands[0].gain_db == 6);

    settings::store restarted(SOUND_PRESETS);
    CHECK(restarted.load(&stored, sizeof(stored)));
    CHECK(!restarted.is_dirty() && restarted.preset_for(PC) == 2 && restarted.sound(1).bands[0].gain_db == 6);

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
    bad.presets[0].sliders[0] = 50; // Flat stays flat
    CHECK(fresh.load(&bad, sizeof(bad)) && fresh.sound(0).num_bands == 0);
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
        "{\"address\":\"00:00:00:00:00:00\",\"preset\":3,\"loudness\":0,\"label\":\"\",\"name\":\"\",\"paired\":false,\"preferred\":false},"
        "{\"address\":\"40:D1:33:0C:36:AD\",\"preset\":1,\"loudness\":0,\"label\":\"PC\",\"name\":\"WORKPC\",\"paired\":true,\"preferred\":false},"
        "{\"address\":\"AC:41:6A:FA:89:03\",\"preset\":3,\"loudness\":0,\"label\":\"\",\"name\":\"\",\"paired\":true,\"preferred\":true},"
        "{\"address\":\"01:02:03:04:05:06\",\"preset\":2,\"loudness\":0,\"label\":\"\",\"name\":\"\",\"paired\":false,\"preferred\":false}]"));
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
    status.connecting = nullptr;
    status.failure = 0x04;
    status.links = 1;
    status.max_links = 2;
    CHECK(contains(send(s, "@status", status), "\"failure\":4,\"links\":1,\"max_links\":2,"));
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
    send(s, "@slider 1 0 60");
    CHECK(ok(send(s, "@forget 40:D1:33:0C:36:AD", status)));
    CHECK(g_result.action == settings::result::unpair && g_result.save && std::memcmp(g_result.address, PC, 6) == 0);
    CHECK(s.is_dirty() && s.saved().presets[1].sliders[0] == -55 && s.current().presets[1].sliders[0] == 60);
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

static void test_loudness()
{
    settings::store s(SOUND_PRESETS);
    const settings::device devices[1] = { { { 0x40, 0xD1, 0x33, 0x0C, 0x36, 0xAD }, "WORKPC", false } };
    settings::live_status status = NOBODY;
    status.devices = devices;
    status.num_devices = 1;
    CHECK(s.loudness(PC) == 0 && !s.is_dirty());

    // Heard at once; undone and saved like the other settings, and the sound settings aren't touched
    CHECK(ok(send(s, "@loudness 40:D1:33:0C:36:AD -6", status)) && g_result.sound_changed && !g_result.save);
    CHECK(s.loudness(PC) == -6 && s.loudness(ECHO) == 0 && s.is_dirty());
    CHECK(contains(send(s, "@get", status), "\"preset\":0,\"loudness\":-6,\"label\":\"\",\"name\":\"WORKPC\""));
    CHECK(std::memcmp(&s.current(), &s.saved(), sizeof(settings::data)) == 0);
    CHECK(ok(send(s, "@undo")) && g_result.sound_changed && s.loudness(PC) == 0 && !s.is_dirty());
    CHECK(ok(send(s, "@loudness 40:D1:33:0C:36:AD -6")) && ok(send(s, "@loudness 40:D1:33:0C:36:AD 0")) && !s.is_dirty());
    CHECK(ok(send(s, "@loudness 40:D1:33:0C:36:AD -6")) && ok(send(s, "@loudness AC:41:6A:FA:89:03 -24")));
    CHECK(s.saved_loudness().entries[0].db == 0);
    CHECK(ok(send(s, "@save")) && g_result.save && !s.is_dirty() && s.saved_loudness().entries[0].db == -24);

    // Through 0 and back is no change, although it is in another place then
    CHECK(ok(send(s, "@loudness 40:D1:33:0C:36:AD 0")) && s.is_dirty());
    CHECK(ok(send(s, "@loudness 40:D1:33:0C:36:AD -6")) && !s.is_dirty());
    CHECK(ok(send(s, "@loudness 40:D1:33:0C:36:AD -7")) && s.is_dirty() && ok(send(s, "@undo")));

    settings::store restarted(SOUND_PRESETS);
    settings::loudness_data stored = s.saved_loudness();
    CHECK(!restarted.load_loudness(&stored, sizeof(stored) - 1));
    CHECK(restarted.load_loudness(&stored, sizeof(stored)));
    CHECK(restarted.loudness(PC) == -6 && restarted.loudness(ECHO) == -24 && !restarted.is_dirty());
    for (const int bad : { 1, -25 })
    {
        stored.entries[3].db = (int8_t)bad;
        CHECK(!restarted.load_loudness(&stored, sizeof(stored)));
    }
    stored = s.saved_loudness();
    stored.version++;
    CHECK(!restarted.load_loudness(&stored, sizeof(stored)) && restarted.loudness(PC) == -6);

    // Forgotten with the device, for good
    CHECK(ok(send(s, "@forget 40:D1:33:0C:36:AD", status)) && g_result.save && g_result.action == settings::result::unpair);
    CHECK(s.loudness(PC) == 0 && s.loudness(ECHO) == -24 && !s.is_dirty());
    CHECK(ok(send(s, "@undo")) && s.loudness(PC) == 0);

    for (int i = 0; i < 16; i++) // Full: the oldest goes
    {
        CHECK(s.loudness(ECHO) == -24);
        char line[64];
        std::snprintf(line, sizeof(line), "@loudness 01:02:03:04:05:%02X -%d", i, i + 1);
        CHECK(ok(send(s, line)));
    }
    const uint8_t first[6] = { 1, 2, 3, 4, 5, 0 }, last[6] = { 1, 2, 3, 4, 5, 15 };
    CHECK(s.loudness(ECHO) == 0 && s.loudness(first) == -1 && s.loudness(last) == -16);
}

// The computer that plays over USB: in the list like a device, but it can't be connected, preferred or unpaired
static void test_computer()
{
    settings::store s(SOUND_PRESETS);
    const std::string ROW = "\"devices\":[{\"address\":\"00:00:00:00:00:00\",\"preset\":";
    settings::live_status computer = NOBODY;
    computer.usb = true;
    settings::live_status both = PC_PLAYING; // A source is connected, but the computer is heard
    both.usb = true;
    CHECK(contains(send(s, "@get"), ROW + "0,\"loudness\":0,\"label\":\"\",\"name\":\"\",\"paired\":false,\"preferred\":false}]"));

    CHECK(ok(send(s, "@source 00:00:00:00:00:00 1")) && ok(send(s, "@source 40:D1:33:0C:36:AD 2")) && ok(send(s, "@loudness 00:00:00:00:00:00 -6")));
    CHECK(s.preset_for(settings::COMPUTER) == 1 && s.loudness(settings::COMPUTER) == -6 && s.loudness(PC) == 0);
    const std::string list = send(s, "@get"); // Once, and first
    CHECK(contains(list, ROW + "1,\"loudness\":-6,") && list.find("00:00:00:00:00:00") == list.rfind("00:00:00:00:00:00"));
    CHECK(contains(send(s, "@status", computer), "\"usb\":true,") && contains(send(s, "@status", computer), "\"preset\":1,"));
    CHECK(contains(send(s, "@status", both), "\"source\":\"40:D1:33:0C:36:AD\"") && contains(send(s, "@status", both), "\"preset\":1,"));
    CHECK(contains(send(s, "@status", PC_PLAYING), "\"preset\":2,"));

    // Another preset for it is heard at once, also after @use; for the source that is only connected, later
    CHECK(ok(send(s, "@use 0", both)) && contains(send(s, "@status", both), "\"preset\":0,"));
    CHECK(ok(send(s, "@source 40:D1:33:0C:36:AD 3", both)) && contains(send(s, "@status", both), "\"preset\":0,"));
    CHECK(ok(send(s, "@source 00:00:00:00:00:00 3", both)) && g_result.sound_changed && contains(send(s, "@status", both), "\"preset\":3,"));
    CHECK(ok(send(s, "@source 00:00:00:00:00:00 1", PC_PLAYING)) && contains(send(s, "@status", PC_PLAYING), "\"preset\":3,"));
    s.source_connected();

    // Saved and loaded like the others
    CHECK(ok(send(s, "@save")) && g_result.save);
    settings::store restarted(SOUND_PRESETS);
    CHECK(restarted.load(&s.saved(), sizeof(settings::data)) && restarted.load_loudness(&s.saved_loudness(), sizeof(settings::loudness_data)));
    CHECK(restarted.preset_for(settings::COMPUTER) == 1 && restarted.loudness(settings::COMPUTER) == -6);

    CHECK(!ok(send(s, "@connect 00:00:00:00:00:00", computer)) && !ok(send(s, "@prefer 00:00:00:00:00:00", computer)));
    CHECK(!ok(send(s, "@disconnect", computer)) && g_result.action == settings::result::none);
    // Switched off and on: at once, so it isn't something to save or undo
    CHECK(s.is_computer_on() && ok(send(s, "@computer 0")) && !s.is_computer_on() && !s.is_dirty() && !g_result.save);
    CHECK(contains(send(s, "@get"), "\"computer\":false,") && ok(send(s, "@undo")) && !s.is_computer_on());
    CHECK(!ok(send(s, "@computer")) && !ok(send(s, "@computer 2")) && !ok(send(s, "@computer 1 1")) && !s.is_computer_on());
    CHECK(s.preset_for(settings::COMPUTER) == 1 && ok(send(s, "@computer 1")) && s.is_computer_on());
    s.load_computer(false);
    CHECK(!s.is_computer_on());

    CHECK(ok(send(s, "@forget 00:00:00:00:00:00", computer)) && g_result.action == settings::result::none);
    CHECK(contains(send(s, "@get"), ROW + "0,\"loudness\":0,"));
}

static void test_width()
{
    settings::store s(SOUND_PRESETS);
    CHECK(s.sound(1).width == 0 && contains(send(s, "@get"), "\"built_in\":1,\"width\":0,\"bands\""));

    // Heard at once; undone and saved like the other settings, and the stored presets aren't touched. Flat stays flat
    CHECK(ok(send(s, "@width 1 40")) && g_result.sound_changed && !g_result.save && s.is_dirty());
    CHECK(s.sound(1).width == 0.4f && s.sound(2).width == 0 && contains(send(s, "@get"), "\"built_in\":1,\"width\":40,\"bands\""));
    CHECK(std::memcmp(&s.current(), &s.saved(), sizeof(settings::data)) == 0);
    for (const char* bad : { "@width 0 40", "@width 1", "@width 1 101", "@width 1 -1", "@width 1 1 1", "@width 4 1", "@width" })
        CHECK(!ok(send(s, bad)));
    CHECK(ok(send(s, "@undo")) && s.sound(1).width == 0 && !s.is_dirty());
    CHECK(ok(send(s, "@width 1 40")) && ok(send(s, "@width 3 100")) && s.saved_widths().percent[1] == 0);
    CHECK(ok(send(s, "@save")) && g_result.save && !s.is_dirty() && s.saved_widths().percent[1] == 40 && s.saved_widths().percent[3] == 100);

    settings::store restarted(SOUND_PRESETS);
    settings::widths_data stored = s.saved_widths();
    CHECK(restarted.load(&s.saved(), sizeof(settings::data)) && !restarted.load_widths(&stored, sizeof(stored) - 1));
    CHECK(restarted.load_widths(&stored, sizeof(stored)) && restarted.sound(1).width == 0.4f && restarted.sound(3).width == 1 && !restarted.is_dirty());
    stored.percent[7] = 50; // There is no such preset: one that is added later starts at 0
    CHECK(restarted.load_widths(&stored, sizeof(stored)) && restarted.saved_widths().percent[7] == 0);
    stored.percent[7] = 101;
    CHECK(!restarted.load_widths(&stored, sizeof(stored)));
    stored = s.saved_widths();
    stored.percent[0] = 1;
    CHECK(!restarted.load_widths(&stored, sizeof(stored)));
    stored = s.saved_widths();
    stored.version++;
    CHECK(!restarted.load_widths(&stored, sizeof(stored)) && restarted.sound(1).width == 0.4f);

    // It stays with its preset when others are added and removed. A copy has it too; Defaults is for the equalizer only
    CHECK(ok(send(s, "@copy 1 Copy")) && s.sound(4).width == 0.4f && ok(send(s, "@add 3 New")) && s.sound(5).width == 0);
    CHECK(ok(send(s, "@factory 1")) && s.sound(1).width == 0.4f);
    CHECK(ok(send(s, "@remove 2")) && s.sound(1).width == 0.4f && s.sound(2).width == 1 && s.sound(3).width == 0.4f && s.sound(4).width == 0);
    CHECK(ok(send(s, "@remove 3")) && ok(send(s, "@remove 3")) && ok(send(s, "@add 1 Again")) && s.sound(3).width == 0);
    CHECK(ok(send(s, "@undo")) && s.sound(2).width == 0 && s.sound(3).width == 1 && !s.is_dirty());
}

static void test_replies()
{
    settings::store s(SOUND_PRESETS);
    CHECK(send(s, "@status", PC_PLAYING) == "@{\"t\":\"status\",\"version\":\"1.0\",\"source\":\"40:D1:33:0C:36:AD\",\"connecting\":\"\",\"playing\":true,\"usb\":false,"
                                            "\"volume\":100,\"gain\":-33,\"load\":62,\"preset\":0,\"devices\":0,\"failure\":0,\"links\":0,\"max_links\":0,\"dirty\":false}");
    CHECK(contains(send(s, "@status"), "\"source\":\"\""));

    // The leveller's built-in values are sent along, also when it has been changed
    CHECK(ok(send(s, "@leveller 2 1 -300 20 50 -600 10 500")));
    CHECK(contains(send(s, "@get"), "\"leveller\":[1,-300,20,50,-600,10,500],\"leveller_defaults\":[1,-350,50,120,-650,5,300]"));

    CHECK(contains(send(s, "@get"), "\"sliders\":[60,250,1000,3000,10000],\"slider_filters\":[[2,110,70],[1,250,70],[1,1000,70],[1,3000,70],[3,7000,70]],"));
    CHECK(contains(send(s, "@get"), "\"min_loudness\":-24,\"max_presets\":10,\"computer\":true,\"built_in\":[\"Flat\",\"Dialogue\",\"Night\",\"Music\"],\"presets\":[{\"name\":\"Flat\""));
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
        CHECK(ok(send(s, "@leveller " + n + " 1 -600 200 180 -960 200 3000")));
        for (int i2 = 0; i2 < 5; i2++)
            CHECK(ok(send(s, "@slider " + n + " " + std::to_string(i2) + " -120")));
        for (int b = 0; b < 4; b++)
            CHECK(ok(send(s, "@band " + n + " " + std::to_string(b) + " 1 20000 -120 1000")));
    }
    std::vector<settings::device> devices(16);
    for (uint8_t i = 0; i < 16; i++)
    {
        devices[i] = { { 1, 2, 3, 4, 5, i }, "thirty-one letters and symbols!", i == 0 };
        CHECK(ok(send(s, "@loudness 01:02:03:04:05:0" + std::string(1, "0123456789ABCDEF"[i]) + " -24")));
    }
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
    test_built_in_presets();
    test_editing();
    test_sliders();
    test_filters_add_to_the_sliders();
    test_adding_and_removing();
    test_bad_commands_change_nothing();
    test_each_source_has_its_preset();
    test_listening_to_a_preset_for_now();
    test_save_undo_and_load();
    test_paired_devices();
    test_bluetooth_name();
    test_loudness();
    test_computer();
    test_width();
    test_replies();

    std::printf("settings: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
