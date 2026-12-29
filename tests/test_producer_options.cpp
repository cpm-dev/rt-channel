#include <gtest/gtest.h>

#include <chrono>
#include <initializer_list>
#include <vector>

#include "rtchan/producer_options.hpp"

namespace {

using namespace std::chrono_literals;

auto parse(std::initializer_list<const char*> args) {
    std::vector<const char*> argv{"producer"};
    argv.insert(argv.end(), args);
    return rtchan::parse_producer_options(static_cast<int>(argv.size()), argv.data());
}

}  // namespace

TEST(ProducerOptions, DefaultsMatchSpec) {
    const auto options = parse({});
    ASSERT_TRUE(options) << options.error();
    EXPECT_EQ(options->name, "/rtchan_spsc");
    EXPECT_EQ(options->period, 1ms);
    EXPECT_EQ(options->priority, 80);
    EXPECT_EQ(options->cpu, 3);
    EXPECT_EQ(options->duration, 0s);
    EXPECT_EQ(options->inject_overrun_every, 0u);
    EXPECT_FALSE(options->help);
}

TEST(ProducerOptions, ParsesEveryOption) {
    const auto options =
        parse({"--name", "rt_test", "--period-us", "250", "--priority", "55", "--cpu", "-1",
               "--duration-s", "10", "--inject-overrun-every", "100"});
    ASSERT_TRUE(options) << options.error();
    EXPECT_EQ(options->name, "rt_test");  // ShmSegment adds the leading '/'
    EXPECT_EQ(options->period, 250us);
    EXPECT_EQ(options->priority, 55);
    EXPECT_EQ(options->cpu, -1);
    EXPECT_EQ(options->duration, 10s);
    EXPECT_EQ(options->inject_overrun_every, 100u);
}

TEST(ProducerOptions, HelpStopsParsing) {
    const auto options = parse({"--help", "--bogus"});
    ASSERT_TRUE(options) << options.error();
    EXPECT_TRUE(options->help);
}

TEST(ProducerOptions, RejectsInvalidInput) {
    const std::initializer_list<const char*> cases[] = {
        {"--bogus"},
        {"--period-us"},          // missing value
        {"--period-us", "0"},     // must be positive
        {"--period-us", "1ms"},   // trailing junk
        {"--period-us", "-5"},    // negative into unsigned
        {"--priority", "0"},      // below range
        {"--priority", "100"},    // above range
        {"--cpu", "-2"},          // only -1 means none
        {"--cpu", "three"},       // not a number
        {"--name", ""},           // empty name
        {"--duration-s", "1.5"},  // not an integer
    };
    for (const auto& args : cases) {
        const auto options = parse(args);
        EXPECT_FALSE(options) << "accepted: " << *args.begin()
                              << (args.size() > 1 ? std::string(" ") + *(args.begin() + 1) : "");
        if (!options) {
            EXPECT_FALSE(options.error().empty());
        }
    }
}
