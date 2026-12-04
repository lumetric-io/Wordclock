#!/usr/bin/env bash
# check-route-auth.sh - probe a clock on the network and confirm that the
# routes meant to be protected are protected.
#
# Usage:
#   tools/check-route-auth.sh <host>                     e.g. wordclock.local
#   tools/check-route-auth.sh <host> --destructive-probes
#
# Every probe is sent WITHOUT credentials and expects a refusal. If a probe is
# wrongly accepted, the action behind it runs: that is the bug this script
# exists to find, so point it at a bench clock. The default set is limited to
# probes whose worst case is a restart. --destructive-probes adds the two whose
# worst case wipes the Wi-Fi settings or the whole configuration.
#
# Not covered: the WiFiManager portal, which only exists on the clock's own
# access point. Check by hand: join Wordclock_AP, then
#   http://192.168.4.1/update   http://192.168.4.1/erase   http://192.168.4.1/info
# must each answer "Not found".
set -uo pipefail

HOST="${1:-}"
[[ -n "${HOST}" ]] || { echo "usage: $0 <host> [--destructive-probes]" >&2; exit 2; }
DESTRUCTIVE=false
[[ "${2:-}" == "--destructive-probes" ]] && DESTRUCTIVE=true
BASE="http://${HOST}"
FAILS=0

code() { curl -s -o /dev/null -m 10 -w '%{http_code}' "$@" 2>/dev/null; }

# expect <label> <allowed codes, space separated> <curl args...>
expect() {
  local label="$1" allowed="$2"; shift 2
  local got; got="$(code "$@")"
  if [[ " ${allowed} " == *" ${got} "* ]]; then
    printf '    ok    %-44s %s\n' "${label}" "${got}"
  else
    printf '    FAIL  %-44s %s (expected %s)\n' "${label}" "${got}" "${allowed// / or }"
    FAILS=$((FAILS + 1))
  fi
}

echo "==> ${BASE}"
[[ "$(code "${BASE}/api/firmware/identity")" == "200" ]] || { echo "    no clock answers at ${BASE}"; exit 2; }
curl -s -m 10 "${BASE}/buildinfo" | tr ',' '\n' | grep -E '"(firmware|version|environment|upload_enabled)"' | sed 's/^/    /'

echo "==> Open by design (dashboard)"
for p in / /dashboard.html /status /getBrightness /getColor /getAutoUpdate /getLogLevel \
         /api/update/channel /api/update/status /api/language /api/dialect /api/wifi; do
  expect "GET ${p}" "200" "${BASE}${p}"
done

echo "==> Admin pages and reads: 401 without credentials"
for p in /admin.html /mqtt.html /logs.html /api/mqtt/config /api/mqtt/status /log \
         /api/logs /api/logs/summary /api/logs/settings "/log/download?date=2026-01-01"; do
  expect "GET ${p}" "401" "${BASE}${p}"
done

echo "==> Admin actions: 401 on POST without credentials"
for p in /restart /checkForUpdate "/setAutoUpdate?state=on" "/setLogLevel?level=INFO" \
         "/setSellMode?state=off" "/api/update/channel?channel=stable" /api/mqtt/clear \
         /api/mqtt/reconnect /api/mqtt/test /api/device/register /api/diag/led \
         /api/logs/settings /api/installBootstrap /setUIPassword; do
  expect "POST ${p}" "401" -X POST "${BASE}${p}"
done

echo "==> The same actions no longer answer to GET (drive-by requests)"
for p in /restart /resetwifi /checkForUpdate "/setAutoUpdate?state=on" "/setLogLevel?level=INFO" \
         "/setSellMode?state=off" /factoryreset; do
  expect "GET ${p}" "404 405" "${BASE}${p}"
done

echo "==> Removed"
expect "GET /factorytoken" "404" "${BASE}/factorytoken"

echo "==> Manual upload"
if curl -s -m 10 "${BASE}/buildinfo" | grep -q '"upload_enabled":true'; then
  echo "    (compiled in: it must ask for the admin login)"
  expect "GET /update.html" "401" "${BASE}/update.html"
  expect "POST /uploadFirmware" "401" -X POST "${BASE}/uploadFirmware"
  expect "POST /uploadFs" "401" -X POST "${BASE}/uploadFs"
  # A real multipart body, refused: nothing may be written. The clock must
  # still report the same firmware afterwards.
  BEFORE="$(curl -s -m 10 "${BASE}/api/firmware/identity")"
  expect "POST /uploadFirmware with a file" "401" -X POST -F "firmwareFile=@$0;filename=fake.bin" "${BASE}/uploadFirmware"
  sleep 3
  AFTER="$(curl -s -m 10 "${BASE}/api/firmware/identity")"
  if [[ -n "${AFTER}" && "${BEFORE}" == "${AFTER}" ]]; then
    printf '    ok    %-44s\n' "clock unchanged after the refused upload"
  else
    printf '    FAIL  %-44s\n' "clock did not answer the same after the refused upload"
    FAILS=$((FAILS + 1))
  fi
else
  echo "    (compiled out)"
  expect "GET /update.html" "404" "${BASE}/update.html"
  expect "POST /uploadFirmware" "404" -X POST "${BASE}/uploadFirmware"
  expect "POST /uploadFs" "404" -X POST "${BASE}/uploadFs"
fi

if ${DESTRUCTIVE}; then
  echo "==> Destructive probes"
  expect "POST /resetwifi" "401" -X POST "${BASE}/resetwifi"
  UPTIME_MS="$( (curl -s -m 10 "${BASE}/api/device/info"; curl -s -m 10 "${BASE}/buildinfo") | grep -o '"uptime_ms":[0-9]*' | cut -d: -f2 | head -1)"
  if [[ -n "${UPTIME_MS}" && "${UPTIME_MS}" -gt 660000 ]]; then
    expect "POST /factoryreset (up $((UPTIME_MS / 60000)) min)" "403" -X POST "${BASE}/factoryreset"
  else
    echo "    skip  POST /factoryreset: uptime is under 11 minutes, inside the window where"
    echo "          it is allowed without a login. Run again later."
  fi
else
  echo "==> Skipped: POST /resetwifi and POST /factoryreset (add --destructive-probes)"
fi

echo ""
if [[ "${FAILS}" == "0" ]]; then echo "All checks passed."; else echo "${FAILS} check(s) failed."; exit 1; fi
