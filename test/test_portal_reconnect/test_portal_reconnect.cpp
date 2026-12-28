#include <gtest/gtest.h>

#include "../../src/portal_reconnect_gate.h"

// millis() is 32 bits on the clock and unsigned long is 64 bits here, so the
// wrap itself cannot be reproduced natively; the subtraction is what covers it.

TEST(PortalReconnectGate, AllowsWhenNobodyIsOnThePortal) {
  PortalReconnectGate gate;
  EXPECT_TRUE(gate.allows(0, 0));
  EXPECT_TRUE(gate.allows(0, 5000000));
}

TEST(PortalReconnectGate, AClientHoldsOffReconnects) {
  PortalReconnectGate gate;
  EXPECT_FALSE(gate.allows(1, 1000));
  EXPECT_FALSE(gate.allows(1, 1000 + PORTAL_CLIENT_HOLD_MS - 1));
}

TEST(PortalReconnectGate, AClientThatStaysCannotKeepTheClockOffline) {
  PortalReconnectGate gate;
  ASSERT_FALSE(gate.allows(1, 1000));
  EXPECT_TRUE(gate.allows(1, 1000 + PORTAL_CLIENT_HOLD_MS));
  EXPECT_TRUE(gate.allows(2, 1000 + PORTAL_CLIENT_HOLD_MS + 60000));
}

TEST(PortalReconnectGate, LeavingEndsTheHoldAndReturningStartsANewOne) {
  PortalReconnectGate gate;
  ASSERT_FALSE(gate.allows(1, 1000));
  EXPECT_TRUE(gate.allows(0, 2000));
  const unsigned long back = 1000 + PORTAL_CLIENT_HOLD_MS;
  EXPECT_FALSE(gate.allows(1, back));
  EXPECT_TRUE(gate.allows(1, back + PORTAL_CLIENT_HOLD_MS));
}

TEST(PortalReconnectGate, ResetForgetsTheClient) {
  PortalReconnectGate gate;
  ASSERT_FALSE(gate.allows(1, 1000));
  gate.reset();
  EXPECT_FALSE(gate.allows(1, 1000 + PORTAL_CLIENT_HOLD_MS));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
