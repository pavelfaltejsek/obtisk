#!/usr/bin/env bash
# Install a WireGuard client config on the Pi and bring the tunnel up on every boot.
#   mac/wg_deploy.sh [user@host] [config]
# Default config: ~/.config/pibridge/wg0.conf (kept outside the repo - it holds the private key).
# The interface name is taken from the file name (wg0.conf -> wg0).
set -euo pipefail
PI_HOST="${1:-${PI_HOST:-pi@pibridge.local}}"
CONF="${2:-$HOME/.config/pibridge/wg0.conf}"
IFACE="$(basename "$CONF" .conf)"

[[ -f "$CONF" ]] || { echo "Config not found: $CONF"; exit 1; }
grep -q '^\[Interface\]' "$CONF" && grep -q '^\[Peer\]' "$CONF" \
  || { echo "$CONF does not look like a WireGuard config"; exit 1; }
grep -qi '^PersistentKeepalive' "$CONF" \
  || echo "WARNING: no PersistentKeepalive - the Pi may be unreachable through the tunnel behind NAT"

# The config travels over ssh stdin, never as a world-readable temp file.
ssh "$PI_HOST" "sudo install -d -m 0700 /etc/wireguard &&
  sudo sh -c 'umask 077; cat > /etc/wireguard/$IFACE.conf'" < "$CONF"

ssh "$PI_HOST" "IFACE=$IFACE sudo -E bash -s" <<'EOF'
set -euo pipefail
export LC_ALL=C.UTF-8
command -v wg-quick >/dev/null || { apt-get update -q && apt-get install -y -q wireguard-tools; }
# DNS-based configs need resolvconf/openresolv for wg-quick; NetworkManager systems use resolvconf shim
if grep -qi '^DNS' "/etc/wireguard/$IFACE.conf" && ! command -v resolvconf >/dev/null; then
  apt-get install -y -q openresolv
fi
# Start only after DHCP gave us an address; retry while the endpoint is not resolvable yet.
install -d "/etc/systemd/system/wg-quick@$IFACE.service.d"
cat > "/etc/systemd/system/wg-quick@$IFACE.service.d/pibridge.conf" <<CONF
[Unit]
Wants=network-online.target
After=network-online.target
StartLimitIntervalSec=0

[Service]
Restart=on-failure
RestartSec=15
CONF
systemctl daemon-reload
systemctl enable -q "wg-quick@$IFACE"
systemctl restart "wg-quick@$IFACE"
sleep 3
systemctl --no-pager --lines=5 status "wg-quick@$IFACE" || true
wg show "$IFACE" | sed -E 's/(private key: ).*/\1(hidden)/'
ip -brief addr show "$IFACE"
EOF
