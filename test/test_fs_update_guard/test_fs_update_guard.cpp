#include <gtest/gtest.h>

#include "../mocks/mock_arduino.h"
#include "../mocks/mock_preferences.h"

// The real guard on top of the Preferences mock. The mock keeps its storage
// across Preferences instances, which is what stands in for "survives a
// reboot": every call below opens NVS afresh, like the firmware does.
#include "../../src/fs_update_guard.cpp"

namespace {

const char* V1 = "ui-nextgen-50x50-26.08.22";
const char* V2 = "ui-nextgen-50x50-26.12.05";

class FsUpdateGuardTest : public ::testing::Test {
protected:
    void SetUp() override { Preferences::reset(); }
    void TearDown() override { Preferences::reset(); }
};

TEST_F(FsUpdateGuardTest, FreshClockMayAttempt) {
    EXPECT_TRUE(FsUpdateGuard::mayAttempt(V1));
    EXPECT_EQ(FsUpdateGuard::attempts(V1), 0);
}

// The case this exists for: the install never makes the versions equal, so
// every boot wants to install again.
TEST_F(FsUpdateGuardTest, GivesUpAfterMaxAttemptsOnTheSameVersion) {
    int installs = 0;
    for (int boot = 0; boot < 20; ++boot) {
        if (!FsUpdateGuard::mayAttempt(V1)) continue;
        FsUpdateGuard::recordAttempt(V1);
        ++installs;
    }
    EXPECT_EQ(installs, FsUpdateGuard::kMaxAttempts);
    EXPECT_FALSE(FsUpdateGuard::mayAttempt(V1));
    EXPECT_EQ(FsUpdateGuard::attempts(V1), FsUpdateGuard::kMaxAttempts);
}

TEST_F(FsUpdateGuardTest, ANewVersionGetsItsOwnAttempts) {
    for (int i = 0; i < FsUpdateGuard::kMaxAttempts; ++i) FsUpdateGuard::recordAttempt(V1);
    ASSERT_FALSE(FsUpdateGuard::mayAttempt(V1));

    EXPECT_TRUE(FsUpdateGuard::mayAttempt(V2));
    FsUpdateGuard::recordAttempt(V2);
    EXPECT_EQ(FsUpdateGuard::attempts(V2), 1);
    // One record only: going back to the old version starts over as well.
    EXPECT_EQ(FsUpdateGuard::attempts(V1), 0);
}

TEST_F(FsUpdateGuardTest, ConfirmClearsTheRecord) {
    FsUpdateGuard::recordAttempt(V1);
    FsUpdateGuard::recordAttempt(V1);
    FsUpdateGuard::confirm();
    EXPECT_EQ(FsUpdateGuard::attempts(V1), 0);
    EXPECT_TRUE(FsUpdateGuard::mayAttempt(V1));
}

// A healthy clock confirms on every check. That must not cost a flash write.
TEST_F(FsUpdateGuardTest, ConfirmWithoutARecordWritesNothing) {
    FsUpdateGuard::confirm();
    FsUpdateGuard::confirm();
    EXPECT_EQ(Preferences::getStorageSize(), 0u);
}

// A download that never reached the partition is not an install.
TEST_F(FsUpdateGuardTest, ForgottenAttemptsDoNotCount) {
    for (int night = 0; night < 30; ++night) {
        ASSERT_TRUE(FsUpdateGuard::mayAttempt(V1)) << "blocked after " << night << " failed downloads";
        FsUpdateGuard::recordAttempt(V1);
        FsUpdateGuard::forgetAttempt(V1);
    }
    EXPECT_EQ(FsUpdateGuard::attempts(V1), 0);
    EXPECT_EQ(Preferences::getStorageSize(), 0u);
}

TEST_F(FsUpdateGuardTest, ForgetTakesOffOneAndOnlyForTheSameVersion) {
    FsUpdateGuard::recordAttempt(V1);
    FsUpdateGuard::recordAttempt(V1);
    FsUpdateGuard::forgetAttempt(V2);
    EXPECT_EQ(FsUpdateGuard::attempts(V1), 2);
    FsUpdateGuard::forgetAttempt(V1);
    EXPECT_EQ(FsUpdateGuard::attempts(V1), 1);
}

// The count is taken before the write, so a write that dies halfway (power
// cut, crash) is on record at the next boot.
TEST_F(FsUpdateGuardTest, AnInterruptedInstallCounts) {
    FsUpdateGuard::recordAttempt(V1);
    // ...reboot here, nothing else was called...
    EXPECT_EQ(FsUpdateGuard::attempts(V1), 1);
}

TEST_F(FsUpdateGuardTest, ManualRequestStartsAfresh) {
    for (int i = 0; i < FsUpdateGuard::kMaxAttempts; ++i) FsUpdateGuard::recordAttempt(V1);
    ASSERT_FALSE(FsUpdateGuard::mayAttempt(V1));
    FsUpdateGuard::reset();
    EXPECT_TRUE(FsUpdateGuard::mayAttempt(V1));
}

TEST_F(FsUpdateGuardTest, NullVersionIsHarmless) {
    FsUpdateGuard::recordAttempt(nullptr);
    FsUpdateGuard::forgetAttempt(nullptr);
    EXPECT_TRUE(FsUpdateGuard::mayAttempt(nullptr));
    EXPECT_EQ(Preferences::getStorageSize(), 0u);
}

}  // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
