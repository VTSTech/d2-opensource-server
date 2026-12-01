#!/bin/bash
# Install/restart the d2linux systemd unit. Run with sudo.
#
# d2linux is the open-source game server; it runs on the HOST (not in compose)
# and is supervised so a crash restarts it instead of leaving the realm with no
# game server ("Server Down" until someone notices).
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
install -m 0644 "$HERE/d2linux.service" /etc/systemd/system/d2linux.service
systemctl daemon-reload
systemctl restart --no-block d2linux.service
echo "restart queued; check: systemctl status d2linux"
