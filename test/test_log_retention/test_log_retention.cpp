#include <gtest/gtest.h>

#include "../../src/log_retention.h"

static const time_t NOW = 1797415200;  // 2026-12-16
static const time_t DAY = 86400;

TEST(LogRetention, BareNameBecomesAFullPath) {
  // What File::name() returns on the clock.
  EXPECT_STREQ("/logs/2026-10-01.log", logFilePath(String("2026-10-01.log")).c_str());
}

TEST(LogRetention, AFullPathStaysAsItIs) {
  EXPECT_STREQ("/logs/2026-10-01.log", logFilePath(String("/logs/2026-10-01.log")).c_str());
  EXPECT_STREQ("/logs/2026-10-01.log", logFilePath(String("logs/2026-10-01.log")).c_str());
}

TEST(LogRetention, KeepsFilesWithinTheRetention) {
  EXPECT_FALSE(logFileExpired(false, NOW, NOW, 7));
  EXPECT_FALSE(logFileExpired(false, NOW - 6 * DAY, NOW, 7));
  EXPECT_FALSE(logFileExpired(false, NOW - 7 * DAY, NOW, 7));
}

TEST(LogRetention, ExpiresOlderFiles) {
  EXPECT_TRUE(logFileExpired(false, NOW - 7 * DAY - 1, NOW, 7));
  EXPECT_TRUE(logFileExpired(false, NOW - 70 * DAY, NOW, 7));
}

TEST(LogRetention, NothingExpiresBeforeTheClockHasTheTime) {
  EXPECT_FALSE(logFileExpired(false, NOW - 70 * DAY, 12, 7));
}

// The line "Time synchronized" opens the dated file, and so prunes, before
// logRewriteUnsynced() has converted the boot log.
TEST(LogRetention, TheBootLogSurvivesUntilItIsConverted) {
  EXPECT_FALSE(logFileExpired(true, 5, NOW, 7));
}

TEST(LogRetention, AnUnsyncedLogWithARealDateExpiresAfterADay) {
  EXPECT_FALSE(logFileExpired(true, NOW - DAY, NOW, 7));
  EXPECT_TRUE(logFileExpired(true, NOW - DAY - 1, NOW, 7));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
