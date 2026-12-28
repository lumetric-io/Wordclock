#include <gtest/gtest.h>

#include "../mocks/mock_arduino.h"
#include "../../src/fs_install_check.h"

TEST(FsInstallCheck, AnotherVersionIsInstalled) {
  EXPECT_EQ(FsInstall::NewVersion, fsInstallNeeded("ui-2", "ui-1", "ui-1", ""));
  EXPECT_EQ(FsInstall::NewVersion, fsInstallNeeded("ui-2", "", "", ""));
}

TEST(FsInstallCheck, MissingMarkerIsInstalledEvenWhenVerifiedBefore) {
  EXPECT_EQ(FsInstall::NewVersion, fsInstallNeeded("ui-2", "", "ui-2", "ui-2"));
}

TEST(FsInstallCheck, VerifiedVersionIsLeftAlone) {
  EXPECT_EQ(FsInstall::UpToDate, fsInstallNeeded("ui-2", "ui-2", "ui-2", ""));
}

TEST(FsInstallCheck, InstalledByOlderFirmwareIsWrittenOnceMore) {
  EXPECT_EQ(FsInstall::Unverified, fsInstallNeeded("ui-2", "ui-2", "", ""));
  EXPECT_EQ(FsInstall::Unverified, fsInstallNeeded("ui-2", "ui-2", "ui-1", "ui-1"));
  EXPECT_EQ(FsInstall::UpToDate, fsInstallNeeded("ui-2", "ui-2", "", "ui-2"));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
