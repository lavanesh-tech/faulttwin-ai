// The load generator (Phase 6) against an in-memory fake database.

#include "faulttwin/chaos/loadgen.hpp"

#include <gtest/gtest.h>

#include <thread>

#include "fake_lab.hpp"

namespace {

using namespace faulttwin::chaos;
using faulttwin::chaos::testing::fake_factory;
using faulttwin::chaos::testing::FakeDb;
using Clock = std::chrono::steady_clock;

LoadgenConfig config(std::uint32_t clients, std::uint32_t rate) {
    LoadgenConfig c;
    c.run_id = "unit-run";
    c.clients = clients;
    c.rate_per_client = rate;
    c.payload_bytes = 16;
    c.seed = 9;
    c.horizon = std::chrono::seconds{30};
    c.reconnect_backoff = std::chrono::milliseconds{100};
    return c;
}

TEST(LoadGenerator, OffersTheScheduledRateAndAcknowledgesEveryWrite) {
    auto db = std::make_shared<FakeDb>();
    LoadGenerator load(fake_factory(db), config(2, 10));
    load.start(Clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds{2300});
    load.stop();
    const auto seconds = load.seconds();
    ASSERT_GE(seconds.size(), 2U);
    EXPECT_EQ(seconds[0].offered, 20U);
    EXPECT_EQ(seconds[1].offered, 20U);
    EXPECT_EQ(seconds[0].ok, 20U);
    const auto acks = load.acks();
    ASSERT_EQ(acks.acked.size(), 2U);
    std::uint64_t acked = 0;
    for (const auto& c : acks.acked) {
        acked += c.size();
    }
    EXPECT_EQ(acked, db->rows.size()) << "every acknowledged write is in the database";
    EXPECT_EQ(load.writer_clients(), 2U);
}

TEST(LoadGenerator, ConnectionLossIsInDoubtAndServerErrorsAreFailures) {
    auto db = std::make_shared<FakeDb>();
    LoadGenerator load(fake_factory(db), config(1, 10));
    const auto t0 = Clock::now();
    load.start(t0);
    std::this_thread::sleep_until(t0 + std::chrono::milliseconds{950});
    db->rejecting = true;
    std::this_thread::sleep_until(t0 + std::chrono::milliseconds{1950});
    db->rejecting = false;
    db->down = true;
    std::this_thread::sleep_until(t0 + std::chrono::milliseconds{2950});
    load.stop();
    const auto s = load.seconds();
    ASSERT_GE(s.size(), 3U);
    EXPECT_EQ(s[0].ok, 10U);
    EXPECT_EQ(s[1].ok, 0U);
    EXPECT_GE(s[1].failed, 9U);
    EXPECT_EQ(s[2].ok, 0U);
    EXPECT_GE(s[2].in_doubt + s[2].failed, 9U);
    EXPECT_GE(s[2].in_doubt, 1U) << "the first request on the lost connection is in doubt";
    EXPECT_GE(s[2].connect_failures, 1U) << "reconnects fail while the server is down";
    const auto acks = load.acks();
    EXPECT_EQ(acks.acked[0].size(), 10U);
    EXPECT_FALSE(acks.in_doubt[0].empty());
}

TEST(LoadGenerator, SpikeClientsAreCountedSeparately) {
    auto db = std::make_shared<FakeDb>();
    LoadGenerator load(fake_factory(db), config(1, 5));
    load.start(Clock::now());
    load.add_spike(3, 10, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds{1500});
    load.stop_spike();
    load.stop();
    const auto s = load.seconds();
    ASSERT_GE(s.size(), 1U);
    EXPECT_EQ(s[0].offered, 5U) << "spike traffic does not change the writers' availability";
    EXPECT_GE(s[0].spike_offered, 20U);
    EXPECT_GE(s[0].spike_ok, 20U);
}

TEST(LoadGenerator, PercentileIsNearestRank) {
    // p is a percentage.
    EXPECT_EQ(percentile({5.0, 1.0, 3.0}, 50.0), std::optional<double>(3.0));
    EXPECT_EQ(percentile({5.0, 1.0, 3.0}, 100.0), std::optional<double>(5.0));
    EXPECT_EQ(percentile({7.0}, 99.0), std::optional<double>(7.0));
}

}  // namespace
