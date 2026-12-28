// Host unit tests for the names of paired devices (device_names.cpp). Run with tests/run_tests.sh.

#include "device_names.h"

#include <cstdio>
#include <cstring>
#include <string>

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

static std::string learned(const std::string& sent)
{
    device_names::list names;
    names.learn(PC, sent.data(), sent.size());
    const char* const name = names.find(PC);
    return name == nullptr ? "(none)" : name;
}

int main()
{
    // Whatever a device sends is safe to show
    CHECK(learned("Echo Dot-8QK") == "Echo Dot-8QK");
    CHECK(learned(std::string("Echo\0junk", 9)) == "Echo");
    CHECK(learned("a\"b\\c\n\x7F" "d") == "a'b/cd");
    CHECK(learned("Anna\xE2\x80\x99s \xF0\x9F\x8E\xB5") == "Anna\xE2\x80\x99s \xF0\x9F\x8E\xB5");
    CHECK(learned("x\xFF\xC0\x80y\xE2\x80") == "xy"); // Not valid UTF-8
    CHECK(learned(std::string(100, 'n')) == std::string(31, 'n'));
    CHECK(learned(std::string(30, 'n') + "\xC3\xA9") == std::string(30, 'n')); // No half characters
    CHECK(learned("") == "(none)" && learned("\x01\x02") == "(none)");

    device_names::list names;
    CHECK(names.learn(PC, "My PC", 5) && names.learn(ECHO, "Echo", 4));
    CHECK(!names.learn(PC, "My PC", 5));      // Nothing new
    CHECK(!names.learn(PC, "", 0));           // Keeps what it has
    CHECK(names.learn(PC, "Other PC", 8) && std::string(names.find(PC)) == "Other PC");

    device_names::list restarted;
    CHECK(restarted.load(&names.current(), sizeof(device_names::data)));
    CHECK(std::string(restarted.find(PC)) == "Other PC" && std::string(restarted.find(ECHO)) == "Echo");
    CHECK(restarted.forget(PC) && !restarted.forget(PC) && restarted.find(PC) == nullptr && restarted.find(ECHO) != nullptr);

    device_names::data bad = names.current();
    CHECK(!restarted.load(&bad, sizeof(bad) - 1));
    bad.version++;
    CHECK(!restarted.load(&bad, sizeof(bad)));
    bad = names.current();
    std::memset(bad.entries[0].name, 'x', sizeof(bad.entries[0].name));
    CHECK(!restarted.load(&bad, sizeof(bad)));
    bad = names.current();
    bad.entries[0].name[0] = '"';
    CHECK(!restarted.load(&bad, sizeof(bad)));
    CHECK(restarted.find(ECHO) != nullptr); // Unchanged

    for (size_t i = 0; i < device_names::MAX_DEVICES; i++) // Full: the oldest goes
    {
        const uint8_t other[6] = { 1, 2, 3, 4, 5, (uint8_t)i };
        CHECK(names.learn(other, "Phone", 5));
    }
    CHECK(names.find(PC) == nullptr && names.find(ECHO) == nullptr);
    const uint8_t first[6] = { 1, 2, 3, 4, 5, 0 };
    CHECK(names.find(first) != nullptr);
    names.clear();
    CHECK(names.find(first) == nullptr);

    std::printf("device_names: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
