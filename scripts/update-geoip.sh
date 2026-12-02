#!/usr/bin/env bash
set -euo pipefail

# Refresh the embedded CC0-1.0 offline IP-to-country MMDB database
# Source: https://github.com/sapics/ip-location-db (geo-whois-asn-country-mmdb, CC0-1.0)
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_FILE="$ROOT_DIR/internal/geoip/data/geoip.mmdb.gz"
TMP_MMDB="$(mktemp /tmp/rdev-geoip-XXXXXX.mmdb)"
trap 'rm -f "$TMP_MMDB"' EXIT

URL="${GEOIP_MMDB_URL:-https://cdn.jsdelivr.net/npm/@ip-location-db/geo-whois-asn-country-mmdb/geo-whois-asn-country.mmdb}"
echo "Downloading $URL ..."
curl -fsSL -L "$URL" -o "$TMP_MMDB"

mkdir -p "$(dirname "$OUT_FILE")"
gzip -9 -c "$TMP_MMDB" > "$OUT_FILE.tmp"
mv -f "$OUT_FILE.tmp" "$OUT_FILE"
ls -lh "$OUT_FILE"

echo "Verifying embedded GeoIP database via go test ..."
(cd "$ROOT_DIR" && go test -v ./internal/geoip/...)
