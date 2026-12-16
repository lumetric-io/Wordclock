#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Erase, write and read back a whole region. Kept free of ESP calls so that
// test/test_flash_selftest can run it against a simulated flash with faults.
//
// Flash provides, with offsets relative to the region and true on success:
//   bool erase(size_t off, size_t len);
//   bool write(size_t off, const uint8_t* data, size_t len);
//   bool read(size_t off, uint8_t* out, size_t len);        // esp_partition_read
//   bool readMapped(size_t off, uint8_t* out, size_t len);  // memory-mapped
//   void progress(size_t done, size_t total);

static const size_t kSlotBlock = 65536;  // the erase unit
static const size_t kSlotChunk = 4096;   // what the OTA updater writes at once

struct SlotResult {
  uint32_t errors = 0;       // a flash call reported a failure
  uint32_t eraseBad = 0;     // bytes that are not 0xFF after the erase
  uint32_t apiBad = 0;       // wrong bytes, read right after writing the block
  uint32_t mappedBad = 0;    // wrong bytes, read after the whole region is written
  uint32_t unwritten = 0;    // of apiBad: still 0xFF, so never programmed
  uint32_t badBlocks = 0;    // blocks with any of the above in the first pass
  size_t firstBad = SIZE_MAX;  // offset of the first wrong byte

  bool ok() const { return !errors && !eraseBad && !apiBad && !mappedBad; }
};

// Data that differs at every offset, so a write that lands in the wrong place
// shows as well.
inline void slotPattern(size_t off, uint32_t seed, uint8_t* out, size_t len) {
  for (size_t i = 0; i < len; i += 4) {
    uint32_t x = (uint32_t)(off + i) * 2654435761u + seed;
    x ^= x >> 15;
    x *= 2246822519u;
    x ^= x >> 13;
    memcpy(out + i, &x, 4);
  }
}

// want and got are scratch buffers of kSlotChunk bytes; size is a multiple of
// kSlotBlock.
template <typename Flash>
SlotResult testSlot(Flash& flash, size_t size, uint32_t seed, uint8_t* want, uint8_t* got) {
  SlotResult r;
  auto bad = [&r](size_t off) {
    if (off < r.firstBad) r.firstBad = off;
  };

  for (size_t block = 0; block < size; block += kSlotBlock) {
    const uint32_t before = r.errors + r.eraseBad + r.apiBad;
    if (!flash.erase(block, kSlotBlock)) r.errors++;
    for (size_t off = block; off < block + kSlotBlock; off += kSlotChunk) {
      if (!flash.read(off, got, kSlotChunk)) r.errors++;
      for (size_t i = 0; i < kSlotChunk; i++) {
        if (got[i] == 0xFF) continue;
        r.eraseBad++;
        bad(off + i);
      }
    }
    for (size_t off = block; off < block + kSlotBlock; off += kSlotChunk) {
      slotPattern(off, seed, want, kSlotChunk);
      if (!flash.write(off, want, kSlotChunk)) r.errors++;
    }
    for (size_t off = block; off < block + kSlotBlock; off += kSlotChunk) {
      slotPattern(off, seed, want, kSlotChunk);
      if (!flash.read(off, got, kSlotChunk)) r.errors++;
      for (size_t i = 0; i < kSlotChunk; i++) {
        if (got[i] == want[i]) continue;
        r.apiBad++;
        if (got[i] == 0xFF) r.unwritten++;
        bad(off + i);
      }
    }
    if (r.errors + r.eraseBad + r.apiBad != before) r.badBlocks++;
    flash.progress(block + kSlotBlock, size);
  }

  // Once more when everything is in place: this also catches a write that
  // damaged a block that had been checked already.
  for (size_t off = 0; off < size; off += kSlotChunk) {
    slotPattern(off, seed, want, kSlotChunk);
    if (!flash.readMapped(off, got, kSlotChunk)) r.errors++;
    for (size_t i = 0; i < kSlotChunk; i++) {
      if (got[i] == want[i]) continue;
      r.mappedBad++;
      bad(off + i);
    }
  }
  return r;
}
