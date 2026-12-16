# Flash self-test

A small firmware that tells a board with a broken flash interface from a good
one. It exists because of one chip (December 2026) on which every firmware
failed to mount LittleFS, formatting failed too, and the product firmware
restarted every 30 seconds, while `esptool` read and wrote the same flash
without a single error. Re-flashing cannot fix that and cannot diagnose it.

## What it checks

The firmware reads flash in two ways: memory-mapped (how code is executed) and
through `esp_partition_read` (how LittleFS reads). On the broken chip the
first was right and the second was not: within every 64 bytes, bytes 32..63
came back as a copy of bytes 0..31. So the test compares the two.

| Line | Meaning | Counts towards FAIL |
|---|---|---|
| `READ` | CRC of the first 64 KiB of the filesystem partition, read through the API in chunks of 4096, 512, 128 and 16 bytes, against the memory-mapped CRC | yes |
| `HEX` | For reads of 32, 33, 64 and 128 bytes: how many bytes differ from the memory-mapped data, and where | yes |
| `WRITE` | Erase 8 blocks, program them in 128-byte steps with an immediate read-back, then re-read through both paths | yes |
| `SLOT` | Once, after both runs: erase the app slot the test does not run from, fill all 4 MB in 4 KiB writes, read every block back, then read the whole slot again memory-mapped | yes |
| `LITTLEFS` | Whether the filesystem that happens to be on the chip mounts | no |
| `PSRAM` | Whether PSRAM is found, and a pattern test if it is | no |

`SLOT` covers the place the first OTA update goes to. The browser flasher reads
back what it writes, which is the other app slot and the filesystem, so without
this line a bad spot there only shows as `Update.end() failed` at the customer.
It is skipped when an earlier check failed.

It does not find everything: Wi-Fi is off and the LEDs draw no current, so
writes that go wrong on a weak supply still pass here.

`LITTLEFS` does not count because a blank partition fails to mount on a good
chip too. `PSRAM` does not count because with the settings of this repo
(`qio_opi`) PSRAM is not found on known-good boards either; the firmware does
not use it.

## Reading the result

A good board prints the same CRC on every `READ` line, `wrong_bytes=0` on
every `HEX` line, all zeroes on the `WRITE` and `SLOT` lines, and
`RESULT: PASS`.

On a failing `SLOT` line `unwritten` counts the bytes that stayed 0xFF, so were
never programmed, and `bad_blocks` how many of the 64 blocks of 64 KiB are hit.

The broken chip printed a different CRC for chunks of 128 bytes and up,
`HEX len=33 wrong_bytes=1 first=32`, about half the bytes bad on `WRITE` under
`immediate_readback_bad` and `later_api_bad` with `later_mmap_bad=0`, and
`RESULT: FAIL`. `later_mmap_bad=0` is the telling part: the data in flash is
right, the read path is not.

## What it costs

The write test erases blocks 512..519 of the filesystem partition (offset
0x200000 in it). On a provisioned clock those blocks may hold data, so
re-flash the filesystem afterwards. The upload replaces app0, and the slot test
leaves the other app slot without a usable firmware.

The browser flasher waits two minutes for `RESULT`. Keep the whole test well
under that: on a good chip it took 44 s from reset to verdict, 34 s of which is
`SLOT` (2026-12-16, Macronix flash).
