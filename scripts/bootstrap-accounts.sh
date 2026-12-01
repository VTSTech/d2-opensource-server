#!/bin/bash
# bootstrap-accounts.sh — idempotently ensure the default realm accounts exist.
# Reads ACCOUNT/PASSWORD pairs from the environment or uses the defaults below.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
D="$ROOT/realm/deploy"
TOKEN="${REALMD_ADMIN_TOKEN:-realmd-local-admin}"
HOST="${D2_LAN_IP:-192.168.0.16}:18080"
ensure() { # name password
  code=$(curl -s -o /tmp/bs.json -w '%{http_code}' -X POST "http://$HOST/admin/accounts" \
    -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
    -d "{\"name\":\"$1\",\"password\":\"$2\"}")
  case "$code" in
    200) echo "account $1: created" ;;
    *) echo "account $1: exists ($code) or failed — see /tmp/bs.json" ;;
  esac
}
ensure test test
ensure VTSTech VTSTech
