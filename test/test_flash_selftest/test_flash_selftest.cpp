#include <gtest/gtest.h>

#include <functional>
#include <vector>

#include "../../tools/flash-selftest/src/slot_test.h"

namespace {

const size_t kSize = 4 * kSlotBlock;

// NOR flash: erasing sets bits, writing only clears them.
struct FakeFlash {
  std::vector<uint8_t> mem = std::vector<uint8_t>(kSize, 0x00);
  std::function<size_t(size_t)> mapWrite = [](size_t o) { return o; };
  std::function<bool(size_t)> dropWrite = [](size_t) { return false; };
  std::function<bool(size_t)> dropErase = [](size_t) { return false; };
  bool failWrites = false;
  bool mirrorApiReads = false;
  size_t lastProgress = 0;

  bool erase(size_t off, size_t len) {
    for (size_t i = off; i < off + len; i++) {
      if (!dropErase(i)) mem[i] = 0xFF;
    }
    return true;
  }
  bool write(size_t off, const uint8_t* d, size_t len) {
    if (failWrites) return false;
    for (size_t i = 0; i < len; i++) {
      if (!dropWrite(off + i)) mem[mapWrite(off + i)] &= d[i];
    }
    return true;
  }
  bool read(size_t off, uint8_t* out, size_t len) {
    for (size_t i = 0; i < len; i++) out[i] = mem[off + (mirrorApiReads ? (i & ~(size_t)32) : i)];
    return true;
  }
  bool readMapped(size_t off, uint8_t* out, size_t len) {
    memcpy(out, &mem[off], len);
    return true;
  }
  void progress(size_t done, size_t) { lastProgress = done; }
};

SlotResult run(FakeFlash& f) {
  std::vector<uint8_t> want(kSlotChunk), got(kSlotChunk);
  return testSlot(f, kSize, 12345, want.data(), got.data());
}

}  // namespace

TEST(SlotTest, GoodFlashPasses) {
  FakeFlash f;
  const SlotResult r = run(f);
  EXPECT_TRUE(r.ok());
  EXPECT_EQ(0u, r.badBlocks);
  EXPECT_EQ(SIZE_MAX, r.firstBad);
  EXPECT_EQ(kSize, f.lastProgress);
}

// What was found on chip A: a program operation that stopped halfway, so the
// rest of 64 bytes stayed 0xFF.
TEST(SlotTest, UnwrittenTailIsFound) {
  FakeFlash f;
  const size_t hole = 2 * kSlotBlock + 0x1234;
  f.dropWrite = [hole](size_t o) { return o >= hole && o < ((hole | 63) + 1); };
  const SlotResult r = run(f);
  EXPECT_FALSE(r.ok());
  EXPECT_GT(r.unwritten, 0u);
  EXPECT_EQ(r.apiBad, r.unwritten);
  EXPECT_EQ(1u, r.badBlocks);
  EXPECT_GE(r.firstBad, hole);
  EXPECT_LE(r.firstBad, hole | 63);
}

TEST(SlotTest, LastByteIsCovered) {
  FakeFlash f;
  f.dropErase = [](size_t o) { return o == kSize - 1; };
  const SlotResult r = run(f);
  EXPECT_FALSE(r.ok());
  EXPECT_EQ(1u, r.eraseBad);
  EXPECT_EQ(kSize - 1, r.firstBad);
}

// A write to the last block that also lands in the first one.
TEST(SlotTest, DamageToACheckedBlockIsFound) {
  FakeFlash f;
  f.mapWrite = [](size_t o) { return o == 3 * kSlotBlock + 8 ? (size_t)8 : o; };
  const SlotResult r = run(f);
  EXPECT_FALSE(r.ok());
  EXPECT_GT(r.mappedBad, 0u);
}

// Chip C: the API path returned bytes 0..31 again for 32..63.
TEST(SlotTest, BrokenReadPathIsFound) {
  FakeFlash f;
  f.mirrorApiReads = true;
  const SlotResult r = run(f);
  EXPECT_FALSE(r.ok());
  EXPECT_GT(r.apiBad, 0u);
  EXPECT_EQ(0u, r.mappedBad);
}

TEST(SlotTest, ReportedWriteErrorsCount) {
  FakeFlash f;
  f.failWrites = true;
  const SlotResult r = run(f);
  EXPECT_FALSE(r.ok());
  EXPECT_EQ(kSize / kSlotChunk, r.errors);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
