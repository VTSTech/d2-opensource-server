#!/bin/bash
# up.sh — bring the Pi's realm up: realmd/redis/postgres (native arm64) plus
# d2linux (i386 under qemu-user).
#
# Always goes down first: a game server's fleet id and its game records live in
# redis, so an in-place recreate can leave a stale fleet entry routing creates
# to a dead server. PG data survives via the pg-data volume.
#
# The engine build is the slow part: the linux/386 builder stage runs emulated
# under binfmt on an arm64 host. It is cached, so only the first run pays.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
D="$ROOT/realm/deploy"

[ -f "$D/.env" ] || { cp "$D/.env.example" "$D/.env"; echo "==> wrote $D/.env — set D2_LAN_IP to this Pi's LAN IP!"; }
[ -n "${D2_GAME_DATA:-}" ] || {
  echo "==> set D2_GAME_DATA to your D2 1.14d install (Blizzard's bytes, not in this repo)"
  echo "    e.g. export D2_GAME_DATA=/path/to/d2-install"
  exit 1
}

cd "$ROOT"
# The engine's Redis client only accepts a numeric IPv4 (ParseIpv4), not a
# hostname. Resolve the redis service to its container IP for --realm-store.
# (Redis is already running from the previous up; its IP is stable on the
# compose network. If this is the very first run, the stack is brought up once
# to resolve it, then recreated.)
export REDIS_IP="$(docker inspect deploy-redis-1 --format '{{range .NetworkSettings.Networks}}{{.IPAddress}}{{end}}' 2>/dev/null || true)"
docker compose -f realm/deploy/compose.yaml -f pi/compose.yaml down
if [ -z "$REDIS_IP" ]; then
  docker compose -f realm/deploy/compose.yaml -f pi/compose.yaml up -d redis
  REDIS_IP="$(docker inspect deploy-redis-1 --format '{{range .NetworkSettings.Networks}}{{.IPAddress}}{{end}}' 2>/dev/null || true)"
fi
[ -n "$REDIS_IP" ] || { echo "==> cannot resolve redis container IP"; exit 1; }
echo "==> redis container IP: $REDIS_IP"
docker compose -f realm/deploy/compose.yaml -f pi/compose.yaml up -d --build

echo "==> waiting for realmd + the game server..."
for i in $(seq 1 90); do
  up=$(docker compose -f realm/deploy/compose.yaml -f pi/compose.yaml ps --status running 2>/dev/null | grep -cE "realmd|d2linux" || true)
  [ "$up" -ge 2 ] && break
  sleep 2
done
docker compose -f realm/deploy/compose.yaml -f pi/compose.yaml ps

echo "==> game server log (i386 under qemu; a D2CRASH_ReportHalt line means it died)"
docker compose -f realm/deploy/compose.yaml -f pi/compose.yaml logs --tail 20 d2linux || true

# via bash, not ./: the exec bit is 0644 in some checkouts of this repo.
bash "$ROOT/scripts/bootstrap-accounts.sh"
