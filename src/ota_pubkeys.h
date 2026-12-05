#pragma once

// The public halves of the keys that may sign an update manifest. Not secret.
// Made 2026-12-05 with tools/ota-keygen.sh; the private halves live outside
// every repository (the active one where releases are signed, the backup one
// offline).
//
// tools/sign-artifact.sh reads this file too: every 64-character hex string in
// it counts as a trusted key. So no other 64-character hex strings in here.
//
// Replacing a key takes a firmware release signed by a key the fleet already
// trusts. Lose both private keys and no clock in the field can be updated
// again. That is the reason there are two.

#define OTA_PUBKEY_ACTIVE_HEX "9c0f16042d74f16b5c16aa47ba5b7df23ae5a8e9b390dc2724114fda183fc08e"
#define OTA_PUBKEY_BACKUP_HEX "3c9f743cf9c778fa6e21c62b23981369848d387d70210909e593275ba6fa4daf"
