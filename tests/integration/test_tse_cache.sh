#!/usr/bin/env bash
set -euo pipefail

prompt=$1
tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-tse-cache.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

# The dispatcher reads stdin whenever it is not a terminal. This test never
# feeds it, so detach stdin; otherwise a caller with an open pipe (a harness,
# `... | bash`) blocks every invocation until EOF.
exec </dev/null

fail() {
    echo "test_tse_cache: $*" >&2
    exit 1
}

export TSE_CACHE_DIR="$tmp/cache"
export XDG_CACHE_HOME="$tmp/xdg"
now=$(date +%s)

# ---------------------------------------------------------------- .tse history

mkdir -p "$TSE_CACHE_DIR/market/123456789"
cat >"$TSE_CACHE_DIR/market/123456789/history.json" <<EOF
{"version":1,"fetched_at":"1404/09/01","fetched_at_iso":"2025-01-01T00:00:00+00:00","fetched_at_epoch":$now,"fetched_during_session":false,"payload":{"rows":[
{"date":"1404/01/01","first_rial":1,"high_rial":2,"low_rial":1,"closing_rial":2,"last_rial":2,"volume_shares":10,"value_rial":20,"trade_count":1},
{"date":"1404/01/02","first_rial":2,"high_rial":3,"low_rial":2,"closing_rial":3,"last_rial":3,"volume_shares":10,"value_rial":30,"trade_count":1},
{"date":"1404/01/03","first_rial":3,"high_rial":4,"low_rial":3,"closing_rial":4,"last_rial":4,"volume_shares":10,"value_rial":40,"trade_count":1}
],"newest_date":"1404/01/03","complete":true}}
EOF

out=$("$prompt" tse 123456789 --offline --unadjusted 2>&1) || fail "offline .tse failed: $out"
grep -q 'Daily history source: cache' <<<"$out" || fail "cache provenance line missing"
grep -q '1404/01/03' <<<"$out" || fail "cached newest session missing"
grep -q '1404/01/01' <<<"$out" || fail "cached oldest session missing"

out=$("$prompt" tse 123456789 --offline --unadjusted --days 2 2>&1) || fail "offline --days failed: $out"
grep -q '1404/01/03' <<<"$out" || fail "--days dropped the newest session"
if grep -q '1404/01/01' <<<"$out"; then
    fail "--days did not trim the returned window"
fi

if "$prompt" tse 999999999 --offline >/dev/null 2>&1; then
    fail "--offline accepted an uncached instrument"
fi

# ------------------------------------------------------------- .tse.intraday

mkdir -p "$XDG_CACHE_HOME/tse" "$TSE_CACHE_DIR/sessions/123456789" "$TSE_CACHE_DIR/intraday/123456789"
cat >"$XDG_CACHE_HOME/tse/instruments.json" <<'EOF'
{"version":4,"fetched_at":"2025-01-01T00:00:00+00:00","source":"test","count":1,"instruments":[{"ins_code":"123456789","symbol":"تست","name":"شرکت تست","isin":"IRO1TEST0001","flow":1,"market":"بورس","board_code":"1","board":"بورس","kind":300,"type":"stock","latin":["test"],"value":1000000,"mcap":1000000000,"traded":true}]}
EOF
cat >"$TSE_CACHE_DIR/sessions/123456789/sessions.json" <<EOF
{"version":1,"fetched_at":"1404/09/01","fetched_at_iso":"2025-01-01T00:00:00+00:00","fetched_at_epoch":$now,"fetched_during_session":false,"payload":{"rows":[{"dEven":"20250101","zTotTran":3,"qTotTran5J":300,"hEven":"091500","pClosing":1050,"pDrCotVal":1050,"priceFirst":1000,"priceMax":1100,"priceMin":1000,"qTotCap":310000},{"dEven":"20250102","zTotTran":2,"qTotTran5J":200,"hEven":"091500","pClosing":1060,"pDrCotVal":1060,"priceFirst":1050,"priceMax":1070,"priceMin":1050,"qTotCap":212000}]}}
EOF
cat >"$TSE_CACHE_DIR/intraday/123456789/20250101.json" <<EOF
{"version":1,"fetched_at":"1404/09/01","fetched_at_iso":"2025-01-01T00:00:00+00:00","fetched_at_epoch":$now,"fetched_during_session":false,"payload":{"rows":[{"hEven":"091500","nTran":1,"pTran":1000,"qTitTran":100},{"hEven":"091600","nTran":2,"pTran":1050,"qTitTran":100},{"hEven":"091700","nTran":3,"pTran":1100,"qTitTran":100}]}}
EOF

out=$("$prompt" tse.intraday test --date 1403/10/12 --no-live --offline 2>&1) || fail "offline .tse.intraday failed: $out"
grep -q 'source: ticks' <<<"$out" || fail "intraday tape was not served from the cache"
grep -q '09:15' <<<"$out" || fail "cached tape bars missing"

if "$prompt" tse.intraday test --date 1403/10/13 --no-live --offline >/dev/null 2>&1; then
    fail "--offline accepted an uncached intraday session"
fi
