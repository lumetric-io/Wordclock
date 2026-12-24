#include <gtest/gtest.h>

#include <cstring>

// The real file, with only the time since start substituted (see the header).
#include "../../src/update_status.cpp"

namespace {

class UpdateStatusTest : public ::testing::Test {
protected:
    void SetUp() override { updateStatusTestReset(); }
    void TearDown() override { updateStatusTestReset(); }
};

// What a clock reports between a start and its first check. The portal takes
// the presence of the name as proof that the firmware knows check_update, so
// "none" has to be there from the first beat, and the age must be absent
// rather than zero: zero would read as "checked this very second".
TEST_F(UpdateStatusTest, NothingCheckedYetIsNoneWithoutAnAge) {
    EXPECT_STREQ(updateCheckResultName(), "none");
    EXPECT_EQ(updateCheckAgeSeconds(), -1);

    updateStatusTestSetUptimeSeconds(86400);
    EXPECT_STREQ(updateCheckResultName(), "none");
    EXPECT_EQ(updateCheckAgeSeconds(), -1);
}

TEST_F(UpdateStatusTest, TheAgeCountsFromTheMomentTheCheckFinished) {
    updateStatusTestSetUptimeSeconds(120);
    noteUpdateCheck(UpdateCheckResult::Current);
    EXPECT_STREQ(updateCheckResultName(), "current");
    EXPECT_EQ(updateCheckAgeSeconds(), 0);

    updateStatusTestSetUptimeSeconds(180);
    EXPECT_EQ(updateCheckAgeSeconds(), 60);

    updateStatusTestSetUptimeSeconds(120 + 3600);
    EXPECT_EQ(updateCheckAgeSeconds(), 3600);
}

// A later check replaces the earlier one entirely: the age starts again, which
// is what the portal closes a check_update command on.
TEST_F(UpdateStatusTest, ALaterCheckStartsTheAgeAgain) {
    updateStatusTestSetUptimeSeconds(100);
    noteUpdateCheck(UpdateCheckResult::Current);
    updateStatusTestSetUptimeSeconds(5000);
    EXPECT_EQ(updateCheckAgeSeconds(), 4900);

    noteUpdateCheck(UpdateCheckResult::Failed);
    EXPECT_STREQ(updateCheckResultName(), "failed");
    EXPECT_EQ(updateCheckAgeSeconds(), 0);

    updateStatusTestSetUptimeSeconds(5030);
    EXPECT_EQ(updateCheckAgeSeconds(), 30);
}

TEST_F(UpdateStatusTest, EveryResultHasItsOwnName) {
    noteUpdateCheck(UpdateCheckResult::Current);
    EXPECT_STREQ(updateCheckResultName(), "current");
    noteUpdateCheck(UpdateCheckResult::Failed);
    EXPECT_STREQ(updateCheckResultName(), "failed");
    noteUpdateCheck(UpdateCheckResult::Blocked);
    EXPECT_STREQ(updateCheckResultName(), "blocked");
    // The names go into a 16 character check on the portal side.
    EXPECT_LT(strlen("current"), 16u);
    EXPECT_LT(strlen("blocked"), 16u);
}

// A check that ends at second 0 of the uptime is still a check: the result
// decides whether there is an age, not the time.
TEST_F(UpdateStatusTest, ACheckInTheFirstSecondStillCounts) {
    noteUpdateCheck(UpdateCheckResult::Blocked);
    EXPECT_EQ(updateCheckAgeSeconds(), 0);
    updateStatusTestSetUptimeSeconds(7);
    EXPECT_EQ(updateCheckAgeSeconds(), 7);
}

// The flag the web UI and MQTT already used is untouched by all this.
TEST_F(UpdateStatusTest, TheRunningFlagIsIndependent) {
    EXPECT_FALSE(is_update_running());
    set_update_running(true);
    noteUpdateCheck(UpdateCheckResult::Current);
    EXPECT_TRUE(is_update_running());
    set_update_running(false);
    EXPECT_FALSE(is_update_running());
    EXPECT_STREQ(updateCheckResultName(), "current");
}

}  // namespace

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
