// Flash self-test for a suspect ESP32-S3 board. See ../README.md.
//
// Reads the filesystem partition two ways and compares them: memory-mapped
// (the path code executes through) and esp_partition_read (the path LittleFS
// uses). Output goes to the ROM console, which on these boards is the
// USB-Serial/JTAG port, so no UART adapter is needed.
//
// The write test erases 8 blocks of the filesystem partition, and the slot
// test erases the whole app slot this program does not run from.

#include <Arduino.h>
#include <LittleFS.h>
#include <esp_flash.h>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_spi_flash.h>

#include "slot_test.h"

extern "C" int ets_printf(const char*, ...);
// The USB-Serial/JTAG FIFO drops output when it is written faster than the
// host drains it, hence the pause after every line.
#define P(...) do { ets_printf(__VA_ARGS__); delay(4); } while (0)

namespace {

const size_t kReadLen = 65536;        // start of the partition, compared read-only
const size_t kWriteBase = 0x200000;   // offset in the partition of the blocks the write test erases
const int kWriteSectors = 8;
const uint32_t kRuns = 2;

const esp_partition_t* part = nullptr;
uint32_t runNo = 0;
uint32_t failures = 0;

uint32_t crc32u(uint32_t crc, const uint8_t* d, size_t n) {
  crc = ~crc;
  while (n--) {
    crc ^= *d++;
    for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1));
  }
  return ~crc;
}

uint32_t rng;
inline uint8_t nextByte() {
  rng ^= rng << 13;
  rng ^= rng >> 17;
  rng ^= rng << 5;
  return (uint8_t)rng;
}

void info() {
  uint32_t id = 0;
  esp_flash_read_id(nullptr, &id);
  P("INFO flash_id=%06x size=%u read_mode=%d heap_int=%u\n", (unsigned)id,
    (unsigned)esp_flash_default_chip->size, (int)esp_flash_default_chip->read_mode,
    (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  P("INFO part %s off=0x%x size=0x%x\n", part->label, (unsigned)part->address, (unsigned)part->size);
}

// Informational only: with the qio_opi settings of this repo PSRAM is not
// found on known-good boards either, and the firmware does not use it.
void testPsram() {
  if (!psramInit()) {
    P("PSRAM not found (info only)\n");
    return;
  }
  const size_t n = 4 * 1024 * 1024;
  uint8_t* p = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
  if (!p) {
    P("PSRAM found, size=%u, alloc failed (info only)\n", (unsigned)ESP.getPsramSize());
    return;
  }
  rng = 0x1234567u + runNo;
  for (size_t i = 0; i < n; i++) p[i] = nextByte();
  rng = 0x1234567u + runNo;
  uint32_t bad = 0;
  for (size_t i = 0; i < n; i++) {
    if (p[i] != nextByte()) bad++;
  }
  P("PSRAM found, size=%u, pattern mismatches=%u (info only)\n", (unsigned)ESP.getPsramSize(), (unsigned)bad);
  free(p);
}

// The API path must return what the memory-mapped path returns, whatever the
// chunk size. On the broken chip only chunks of 32 bytes or less did.
void testRead() {
  const void* m = nullptr;
  spi_flash_mmap_handle_t h;
  if (esp_partition_mmap(part, 0, kReadLen, SPI_FLASH_MMAP_DATA, &m, &h) != ESP_OK) {
    P("READ mmap failed FAIL\n");
    failures++;
    return;
  }
  const uint8_t* mp = (const uint8_t*)m;
  const uint32_t want = crc32u(0, mp, kReadLen);
  P("READ mmap crc=%08x\n", (unsigned)want);

  uint8_t* buf = (uint8_t*)heap_caps_malloc(4096, MALLOC_CAP_INTERNAL);
  static const size_t chunks[] = {4096, 512, 128, 16};
  for (size_t c : chunks) {
    uint32_t crc = 0;
    esp_err_t err = ESP_OK;
    for (size_t off = 0; off < kReadLen && err == ESP_OK; off += c) {
      err = esp_partition_read(part, off, buf, c);
      crc = crc32u(crc, buf, c);
    }
    const bool ok = err == ESP_OK && crc == want;
    P("READ api chunk=%u err=%d crc=%08x %s\n", (unsigned)c, (int)err, (unsigned)crc, ok ? "ok" : "FAIL");
    if (!ok) failures++;
  }

  static const size_t lens[] = {32, 33, 64, 128};
  for (size_t n : lens) {
    memset(buf, 0xEE, 256);
    esp_partition_read(part, 0x1000, buf, n);
    int bad = 0, first = -1, last = -1;
    for (size_t i = 0; i < n; i++) {
      if (buf[i] != mp[0x1000 + i]) {
        bad++;
        if (first < 0) first = (int)i;
        last = (int)i;
      }
    }
    P("HEX len=%u wrong_bytes=%d first=%d last=%d %s\n", (unsigned)n, bad, first, last, bad ? "FAIL" : "ok");
    if (bad) failures++;
  }

  // The bytes themselves, once, so a failure can be read rather than counted.
  if (runNo == 1) {
    memset(buf, 0xEE, 256);
    esp_partition_read(part, 0x1000, buf, 128);
    for (int row = 0; row < 128; row += 16) {
      char flash[40], api[40];
      for (int i = 0; i < 16; i++) {
        sprintf(flash + i * 2, "%02x", mp[0x1000 + row + i]);
        sprintf(api + i * 2, "%02x", buf[row + i]);
      }
      P("HEX %3d flash=%s api=%s\n", row, flash, api);
    }
  }

  free(buf);
  spi_flash_munmap(h);
}

// Informational only: a blank partition fails to mount on a good chip too.
void testLittleFs() {
  const bool ok = LittleFS.begin(false, "/littlefs", 10, part->label);
  int files = 0;
  if (ok) {
    File root = LittleFS.open("/");
    for (File f = root.openNextFile(); f; f = root.openNextFile()) files++;
    LittleFS.end();
  }
  P("LITTLEFS mount=%s files_in_root=%d (info only)\n", ok ? "ok" : "failed", files);
}

// Erase, program in 128-byte steps with an immediate read-back (what littlefs
// does after every program), then re-read each block through both paths.
// later_mmap_bad=0 with later_api_bad>0 means the data in flash is right and
// the API read path is not.
void testWrite() {
  uint8_t* want = (uint8_t*)heap_caps_malloc(4096, MALLOC_CAP_INTERNAL);
  uint8_t* got = (uint8_t*)heap_caps_malloc(4096, MALLOC_CAP_INTERNAL);
  uint32_t errs = 0, eraseBad = 0, immBad = 0, apiBad = 0, mapBad = 0;
  bool shown = false;

  for (int s = 0; s < kWriteSectors; s++) {
    const size_t off = kWriteBase + (size_t)s * 4096;
    if (esp_partition_erase_range(part, off, 4096) != ESP_OK) errs++;
    if (esp_partition_read(part, off, got, 4096) != ESP_OK) errs++;
    for (int i = 0; i < 4096; i++) {
      if (got[i] != 0xFF) eraseBad++;
    }

    rng = 0xC0FFEE01u + s + runNo * 131;
    for (int i = 0; i < 4096; i++) want[i] = nextByte();

    for (int o = 0; o < 4096; o += 128) {
      if (esp_partition_write(part, off + o, want + o, 128) != ESP_OK) errs++;
      if (esp_partition_read(part, off + o, got, 128) != ESP_OK) errs++;
      for (int i = 0; i < 128; i++) {
        if (got[i] == want[o + i]) continue;
        immBad++;
        if (!shown) {
          shown = true;
          P("WRITE first mismatch block=%d off=0x%x want=%02x got=%02x\n", s, o + i, want[o + i], got[i]);
        }
      }
    }

    if (esp_partition_read(part, off, got, 4096) != ESP_OK) errs++;
    for (int i = 0; i < 4096; i++) {
      if (got[i] != want[i]) apiBad++;
    }

    const void* m = nullptr;
    spi_flash_mmap_handle_t h;
    if (esp_partition_mmap(part, off, 4096, SPI_FLASH_MMAP_DATA, &m, &h) == ESP_OK) {
      const uint8_t* mp = (const uint8_t*)m;
      for (int i = 0; i < 4096; i++) {
        if (mp[i] != want[i]) mapBad++;
      }
      spi_flash_munmap(h);
    } else {
      errs++;
    }
  }

  const bool bad = errs || eraseBad || immBad || apiBad || mapBad;
  P("WRITE blocks=%d api_errors=%u erase_notFF=%u immediate_readback_bad=%u later_api_bad=%u later_mmap_bad=%u %s\n",
    kWriteSectors, (unsigned)errs, (unsigned)eraseBad, (unsigned)immBad, (unsigned)apiBad, (unsigned)mapBad,
    bad ? "FAIL" : "ok");
  if (bad) failures++;

  free(want);
  free(got);
}

struct PartitionFlash {
  const esp_partition_t* p;

  bool erase(size_t off, size_t len) { return esp_partition_erase_range(p, off, len) == ESP_OK; }
  bool write(size_t off, const uint8_t* d, size_t len) { return esp_partition_write(p, off, d, len) == ESP_OK; }
  bool read(size_t off, uint8_t* out, size_t len) { return esp_partition_read(p, off, out, len) == ESP_OK; }
  bool readMapped(size_t off, uint8_t* out, size_t len) {
    const void* m = nullptr;
    spi_flash_mmap_handle_t h;
    if (esp_partition_mmap(p, off, len, SPI_FLASH_MMAP_DATA, &m, &h) != ESP_OK) return false;
    memcpy(out, m, len);
    spi_flash_munmap(h);
    return true;
  }
  void progress(size_t done, size_t total) {
    if (done % (total / 4) == 0) P("SLOT %s %u%%\n", p->label, (unsigned)(done * 100 / total));
    delay(1);
  }
};

// The slot the next OTA update goes to. Nothing else looks at it before a
// clock ships: the flasher reads back only what it writes, and that is the
// other slot. Runs once, because it takes the larger part of a minute and the
// browser flasher waits two minutes for a verdict.
void testUpdateSlot() {
  const esp_partition_t* slot = esp_ota_get_next_update_partition(nullptr);
  if (!slot || slot == esp_ota_get_running_partition()) {
    P("SLOT no second app slot in the partition table FAIL\n");
    failures++;
    return;
  }
  uint8_t* want = (uint8_t*)heap_caps_malloc(kSlotChunk, MALLOC_CAP_INTERNAL);
  uint8_t* got = (uint8_t*)heap_caps_malloc(kSlotChunk, MALLOC_CAP_INTERNAL);
  if (!want || !got) {
    P("SLOT out of memory FAIL\n");
    failures++;
    free(want);
    free(got);
    return;
  }
  P("SLOT %s off=0x%x size=0x%x, takes up to a minute\n", slot->label, (unsigned)slot->address, (unsigned)slot->size);
  PartitionFlash flash{slot};
  const uint32_t start = millis();
  const SlotResult r = testSlot(flash, slot->size, esp_random(), want, got);
  // No pattern left where a bootloader could look for an app.
  esp_partition_erase_range(slot, 0, 4096);
  P("SLOT %s api_errors=%u erase_notFF=%u api_bad=%u unwritten=%u mmap_bad=%u bad_blocks=%u ms=%u %s\n",
    slot->label, (unsigned)r.errors, (unsigned)r.eraseBad, (unsigned)r.apiBad, (unsigned)r.unwritten,
    (unsigned)r.mappedBad, (unsigned)r.badBlocks, (unsigned)(millis() - start), r.ok() ? "ok" : "FAIL");
  if (!r.ok()) {
    if (r.firstBad != SIZE_MAX) P("SLOT %s first wrong byte at flash 0x%x\n", slot->label, (unsigned)(slot->address + r.firstBad));
    failures++;
  }
  free(want);
  free(got);
}

}  // namespace

void setup() {
  delay(1500);
  part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
}

void loop() {
  if (!part) {
    P("RESULT: FAIL (no filesystem partition in the partition table)\n");
    delay(6000);
    return;
  }
  if (runNo < kRuns) {
    runNo++;
    P("=== flash self-test, run %u of %u ===\n", (unsigned)runNo, (unsigned)kRuns);
    info();
    testPsram();
    testRead();
    testLittleFs();
    testWrite();
    // After the last run, and not on a chip that has already failed.
    if (runNo == kRuns) {
      if (failures) {
        P("SLOT skipped, earlier checks failed\n");
      } else {
        testUpdateSlot();
      }
    }
  }
  if (runNo >= kRuns) {
    if (failures) {
      P("RESULT: FAIL (%u failing checks in %u runs)\n", (unsigned)failures, (unsigned)runNo);
    } else {
      P("RESULT: PASS (%u runs, update slot checked)\n", (unsigned)runNo);
    }
  }
  delay(6000);
}
