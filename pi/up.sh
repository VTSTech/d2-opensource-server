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

# Vanilla+ feature gates live in d2vp.ini beside the game data (mounted at
# /d2vp.ini, the exe dir). Seed it with both features on when missing - the
# engine's own template now defaults these to 1 too, but a pre-existing file
# is never overwritten.
if [ ! -f "$D2_GAME_DATA/d2vp.ini" ]; then
  cat > "$D2_GAME_DATA/d2vp.ini" <<'EOF'
[features]
alt_toggle=1
portable_save=1
auto_gold=1
globe_persistent=1
item_ilvl=1
shared_stash=1
gamble_refresh=1
no_panel_shift=1
mana_burn_fix=1
shift_compare=1
EOF
  echo "==> wrote $D2_GAME_DATA/d2vp.ini (shared_stash=1, gamble_refresh=1)"
fi

cd "$ROOT"
# The engine's Redis client only accepts a numeric IPv4 (ParseIpv4), not a
# hostname. The full `up --build` can RECREATE redis (new container, new IP),
# so resolve the IP only AFTER the stack is up, then recreate d2linux with it.
#
# Raise the rebuild flag for the public site's status strip: the emulated
# linux/386 build stage is ~1.8 h, and players should see "rebuilding" instead
# of a stale "server down". Cleared on exit (including failure).
REBUILD_FLAG="${D2_REBUILD_FLAG:-$HOME/realm-rebuilding}"
touch "$REBUILD_FLAG"
trap 'rm -f "$REBUILD_FLAG"' EXIT

# Resolve the redis container IP up front so `down` never sees a blank
# --realm-store, then RE-resolve after `up` because the network is recreated and
# redis comes back on a new IP.
redis_ip() { docker inspect deploy-redis-1 --format '{{range .NetworkSettings.Networks}}{{.IPAddress}}{{end}}' 2>/dev/null || true; }
export REDIS_IP="$(redis_ip)"
docker compose -f realm/deploy/compose.yaml -f pi/compose.yaml down
docker compose -f realm/deploy/compose.yaml -f pi/compose.yaml up -d --build
export REDIS_IP="$(redis_ip)"
[ -n "$REDIS_IP" ] || { echo "==> cannot resolve redis container IP"; exit 1; }
echo "==> redis container IP: $REDIS_IP"
# Recreate d2linux so --realm-store carries the resolved IP (the first pass had
# none, and the engine would retry "connect-refused" forever).
docker compose -f realm/deploy/compose.yaml -f pi/compose.yaml up -d --force-recreate --no-build d2linux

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
