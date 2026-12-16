#include <gtest/gtest.h>

#include "../../src/led_fade.h"
#include "../../src/led_power.h"
#include "../../src/led_power_guard.h"

namespace {

const std::vector<uint8_t> FOREST = {0x2D, 0x5F, 0x3F, 0};
const std::vector<uint8_t> BONE = {0xF5, 0xF2, 0xED, 0};
const uint32_t LIT = 27;     // most LEDs a 50x50 lights at once
const uint32_t TOTAL = 141;  // LEDs on its strip

uint32_t currentMa(const LedFade& f) {
  uint32_t sum = 0;
  for (size_t i = 0; i < 4; ++i) sum += f.at(i);
  return ledEstimateMilliamps(sum * LIT, TOTAL);
}

uint32_t diff(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

void settle(LedFade& f, unsigned long& now) {
  for (int i = 0; i < 30; ++i) f.advance(now += LedFade::STEP_MS);
}

}  // namespace

TEST(LedFade, FirstTargetFadesInFromBlack) {
  LedFade f;
  f.setTarget(BONE, 1000);
  EXPECT_EQ(0, f.at(0));
  f.advance(1050);
  EXPECT_GT(f.at(0), 0);
  EXPECT_LT(f.at(0), 0x40);
  unsigned long now = 1050;
  settle(f, now);
  EXPECT_FALSE(f.active());
  for (size_t i = 0; i < 4; ++i) EXPECT_EQ(BONE[i], f.at(i));
}

TEST(LedFade, SameTargetDoesNotRestart) {
  LedFade f;
  unsigned long now = 0;
  for (int i = 0; i <= 20; ++i) f.setTarget(BONE, now += 20);
  EXPECT_FALSE(f.active());
}

TEST(LedFade, NewTargetContinuesFromWhatIsShown) {
  LedFade f;
  unsigned long now = 0;
  f.setTarget(BONE, now);
  for (int i = 0; i < 10; ++i) f.advance(now += 20);
  const uint8_t shown = f.at(0);
  f.setTarget(FOREST, now);
  EXPECT_EQ(shown, f.at(0));
}

TEST(LedFade, StalledLoopDoesNotJump) {
  LedFade f;
  unsigned long now = 0;
  f.setTarget(FOREST, now);
  settle(f, now);
  f.setTarget(BONE, now);
  const uint32_t before = currentMa(f);
  f.advance(now + 5000);
  EXPECT_TRUE(f.active());
  EXPECT_LT(diff(currentMa(f), before), 200u);
}

TEST(LedFade, BlackIsImmediate) {
  LedFade f;
  unsigned long now = 0;
  f.setTarget(BONE, now);
  settle(f, now);
  f.toBlack();
  EXPECT_EQ(0, f.at(0));
  EXPECT_FALSE(f.active());
  f.setTarget(BONE, now);
  EXPECT_EQ(0, f.at(0)) << "switching on again must fade in, not jump";
}

// The acceptance test of the report, on paper: twenty quick changes between a
// dark and a heavy colour at full brightness.
TEST(LedFade, TwentyQuickChangesStaySmallSteps) {
  LedFade f;
  unsigned long now = 0;
  f.setTarget(FOREST, now);
  settle(f, now);
  uint32_t prev = currentMa(f);
  uint32_t worst = 0;
  for (int change = 0; change < 20; ++change) {
    const auto& target = change % 2 ? FOREST : BONE;
    for (int step = 0; step < 15; ++step) {  // 300 ms, shorter than the fade
      f.setTarget(target, now += LedFade::STEP_MS);
      worst = std::max(worst, diff(currentMa(f), prev));
      prev = currentMa(f);
    }
  }
  EXPECT_LT(worst, 100u);  // the unfaded step is about 1100 mA
}

TEST(LedPower, NormalColoursAreNotDimmed) {
  const uint32_t bone = (0xF5 + 0xF2 + 0xED) * LIT;
  EXPECT_EQ(256, ledPowerScale(bone, TOTAL, 2000));
  EXPECT_EQ(256, ledPowerScale(3 * 255 * LIT, TOTAL, 2000));
}

TEST(LedPower, AllFourChannelsAreBroughtWithinBudget) {
  const uint32_t sum = 4 * 255 * LIT;
  ASSERT_GT(ledEstimateMilliamps(sum, TOTAL), 2000u);
  const uint16_t scale = ledPowerScale(sum, TOTAL, 2000);
  const uint32_t scaled = 4u * ledApplyPowerScale(255, scale) * LIT;
  EXPECT_LE(ledEstimateMilliamps(scaled, TOTAL), 2000u);
  EXPECT_GT(ledEstimateMilliamps(scaled, TOTAL), 1950u);
}

TEST(LedPower, WholeStripLitStaysWithinBudget) {
  const uint16_t scale = ledPowerScale(4 * 255 * TOTAL, TOTAL, 2000);
  const uint32_t scaled = 4u * ledApplyPowerScale(255, scale) * TOTAL;
  EXPECT_LE(ledEstimateMilliamps(scaled, TOTAL), 2000u);
}

TEST(LedPower, ZeroMeansNoLimit) {
  EXPECT_EQ(256, ledPowerScale(4 * 255 * 600, 600, 0));
}

TEST(LedPower, BudgetBelowIdleGivesBlack) {
  EXPECT_EQ(0, ledPowerScale(1000, 600, 500));
}

TEST(LedPowerGuard, EachBrownoutLowersTheLimitToTheFloor) {
  uint16_t ma = 0;
  const uint16_t expected[] = {1800, 1620, 1458, 1312, 1180, 1062, 955, 859, 773,
                               695,  625,  562,  505,  454,  408,  400, 400};
  for (uint16_t want : expected) {
    ma = ledPowerLimitForBoot(2000, ma, LedPowerBoot::Brownout);
    EXPECT_EQ(want, ma);
  }
}

TEST(LedPowerGuard, OtherRestartsKeepWhatWasLearned) {
  EXPECT_EQ(888, ledPowerLimitForBoot(2000, 888, LedPowerBoot::Other));
  EXPECT_EQ(2000, ledPowerLimitForBoot(2000, 0, LedPowerBoot::Other));
}

TEST(LedPowerGuard, PowerCycleRestoresTheProductLimit) {
  EXPECT_EQ(2000, ledPowerLimitForBoot(2000, 592, LedPowerBoot::PowerOn));
}

TEST(LedPowerGuard, ProductWithoutLimitStaysWithout) {
  EXPECT_EQ(0, ledPowerLimitForBoot(0, 592, LedPowerBoot::Brownout));
}

TEST(LedPowerGuard, NonsenseInStorageIsIgnored) {
  EXPECT_EQ(2000, ledPowerLimitForBoot(2000, 9999, LedPowerBoot::Other));
  EXPECT_EQ(2000, ledPowerLimitForBoot(2000, 5, LedPowerBoot::Other));
}

TEST(LedPowerGuard, BrownoutsAreCountedSinceThePowerCycle) {
  EXPECT_EQ(1, ledBrownoutCountForBoot(0, LedPowerBoot::Brownout));
  EXPECT_EQ(8, ledBrownoutCountForBoot(7, LedPowerBoot::Brownout));
  EXPECT_EQ(7, ledBrownoutCountForBoot(7, LedPowerBoot::Other));
  EXPECT_EQ(0, ledBrownoutCountForBoot(7, LedPowerBoot::PowerOn));
  EXPECT_EQ(65535, ledBrownoutCountForBoot(65535, LedPowerBoot::Brownout));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
