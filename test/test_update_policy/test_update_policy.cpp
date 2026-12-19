#include <gtest/gtest.h>

#include "../mocks/mock_arduino.h"
#include "../../src/update_policy.h"

TEST(UpdatePolicy, FailedWriteKeepsThePowerDown) {
  EXPECT_EQ(UPDATE_TX_POWER_START, nextUpdateTxPower(UPDATE_TX_POWER_START, FlashAttempt::WriteFailed));
  EXPECT_EQ(52, nextUpdateTxPower(52, FlashAttempt::WriteFailed));
}

TEST(UpdatePolicy, FailedDownloadsStepUpToFullPower) {
  const int second = nextUpdateTxPower(UPDATE_TX_POWER_START, FlashAttempt::DownloadFailed);
  EXPECT_EQ(52, second);
  const int third = nextUpdateTxPower(second, FlashAttempt::DownloadFailed);
  EXPECT_EQ(78, third);
  EXPECT_EQ(78, nextUpdateTxPower(third, FlashAttempt::DownloadFailed));
}

TEST(UpdatePolicy, VerifiedFilesystemFieldWins) {
  EXPECT_TRUE(chooseFsManifestUrl("old", "new") == "new");
}

TEST(UpdatePolicy, ChannelWithoutTheNewFieldStillWorks) {
  EXPECT_TRUE(chooseFsManifestUrl("old", "") == "old");
  EXPECT_TRUE(chooseFsManifestUrl("", "") == "");
}

TEST(UpdatePolicy, AFewInterruptionsAreAllowed) {
  EXPECT_GE(MAX_INTERRUPTED_UPDATES, 2);
  EXPECT_LE(MAX_INTERRUPTED_UPDATES, 5);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

TEST(UpdatePolicy, ProductWithoutTrackReadsThePlainChannelFile) {
  EXPECT_TRUE(channelFilePath("nextgen-mini", "stable", "nextgen-mini", "") == "nextgen-mini/channels/stable.json");
}

TEST(UpdatePolicy, TrackMovesTheProductsOwnChannels) {
  EXPECT_TRUE(channelFilePath("nextgen-50x50", "early", "nextgen-50x50", "gen2") ==
              "nextgen-50x50/channels/gen2/early.json");
}

TEST(UpdatePolicy, TrackLeavesOtherProductsAlone) {
  EXPECT_TRUE(channelFilePath("nextgen-bootstrap", "stable", "nextgen-50x50", "gen2") ==
              "nextgen-bootstrap/channels/stable.json");
}
