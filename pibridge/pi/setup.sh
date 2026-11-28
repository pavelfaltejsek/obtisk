#!/usr/bin/env bash
# Raspberry Pi setup: TM-T88V print bridge + SportIdent serial-over-TCP (ser2net).
# Idempotent - safe to run again after changes. Usage: sudo bash setup.sh
# Optional SPI LCD (needs reboot): sudo LCD=1 bash setup.sh (3.2" Waveshare 3.2 B clone) or LCD=st7789v (2.0" GMT020-02)
# Optional I2S sound (needs reboot): AUDIO=max98357a (MAX98357A amp) or AUDIO=hifiberry-dac (PCM5102A DAC)
set -euo pipefail
export LC_ALL=C.UTF-8   # the Mac sends its cs_CZ locale over ssh; not installed on the Pi

SRC_DIR="$(cd "$(dirname "$0")" && pwd)"
APP_DIR=/opt/pibridge
CONF_DIR=/etc/pibridge
SVC_USER=pibridge

[[ $EUID -eq 0 ]] || { echo "Run as root: sudo bash $0"; exit 1; }

echo "==> Packages"
apt-get update -q
DEBIAN_FRONTEND=noninteractive apt-get install -y -q python3-aiohttp ser2net usbutils cups cups-filters \
  python3-libgpiod console-setup-linux alsa-utils

echo "==> Service user"
id -u "$SVC_USER" >/dev/null 2>&1 || \
  useradd --system --no-create-home --shell /usr/sbin/nologin "$SVC_USER"
usermod -aG lp,audio "$SVC_USER"

echo "==> Application files"
install -d "$APP_DIR" "$APP_DIR/web" "$CONF_DIR"
install -m 0755 "$SRC_DIR/tm88_bridge.py" "$APP_DIR/"
install -m 0644 "$SRC_DIR/escpos_preview.py" "$APP_DIR/"
install -m 0755 "$SRC_DIR/si_bridge.py" "$APP_DIR/"
install -m 0644 "$SRC_DIR/si_protocol.py" "$SRC_DIR/announce.py" "$SRC_DIR/pull.py" "$APP_DIR/"
install -m 0755 "$SRC_DIR/lcd_status.py" "$APP_DIR/"
install -m 0644 "$SRC_DIR"/web/* "$APP_DIR/web/"
if [[ ! -f "$CONF_DIR/tm88.env" ]]; then
  install -m 0640 -g "$SVC_USER" "$SRC_DIR/tm88.env.example" "$CONF_DIR/tm88.env"
  echo "    created $CONF_DIR/tm88.env - edit POLL_URL/ACK_URL/tokens there"
fi
if [[ ! -f "$CONF_DIR/si.env" ]]; then
  install -m 0640 -g "$SVC_USER" "$SRC_DIR/si.env.example" "$CONF_DIR/si.env"
  echo "    created $CONF_DIR/si.env - set PULL_URL/PULL_TOKEN there for passive mode"
fi

echo "==> udev rules"
cat > /etc/udev/rules.d/99-pibridge.rules <<'EOF'
# Epson TM-T88V, USB interface in "Printer class" mode (check IDs with lsusb; 0e02 seen on real HW)
SUBSYSTEM=="usbmisc", KERNEL=="lp*", ATTRS{idVendor}=="04b8", ATTRS{idProduct}=="0e02|0202", SYMLINK+="tm88", GROUP="lp", MODE="0660"
# SportIdent BSM7/BSM8-USB and SRR USB dongle (Silicon Labs CP210x); every device also gets
# /dev/sportident-ttyUSBn so si-bridge reads all of them (/dev/sportident = the last one, for ser2net)
SUBSYSTEM=="tty", ATTRS{idVendor}=="10c4", ATTRS{idProduct}=="800a", SYMLINK+="sportident sportident-%k", GROUP="dialout", MODE="0660"
# SportIdent BSM7-RS232 behind a Prolific PL2303 USB-serial adapter
SUBSYSTEM=="tty", ATTRS{idVendor}=="067b", ATTRS{idProduct}=="23a3", SYMLINK+="sportident sportident-%k", GROUP="dialout", MODE="0660"
EOF
# system-config-printer-udev would auto-create a usb:// CUPS queue for the
# TM-T88V; its backend detaches usblp and steals the printer from the bridge.
printf '# masked by pibridge: tm88-bridge owns the printer, CUPS prints via socket://127.0.0.1:9100\n' \
  > /etc/udev/rules.d/70-printers.rules
udevadm control --reload
udevadm trigger

echo "==> ser2net (SportIdent on TCP 10001)"
[[ -f /etc/ser2net.yaml && ! -f /etc/ser2net.yaml.orig ]] && cp /etc/ser2net.yaml /etc/ser2net.yaml.orig
install -m 0644 "$SRC_DIR/ser2net.yaml" /etc/ser2net.yaml

echo "==> LCD"
BOOT_CFG=/boot/firmware/config.txt
case "${LCD:-}" in
  1|waveshare32b)
    LCD_COMMENT='3.2" SPI LCD (Waveshare 3.2 B clone), K1 button on GPIO23'
    LCD_OVERLAY='dtoverlay=fbtft,spi0-0,waveshare32b,dc_pin=22,reset_pin=27,rotate=270,speed=16000000' ;;
  st7789v)
    # GMT020-02 2.0" IPS 240x320, no backlight pin; rotated to 320x240 landscape
    LCD_COMMENT='2.0" SPI LCD GMT020-02 (ST7789V), DC=GPIO25 RST=GPIO27 CS=CE0'
    LCD_OVERLAY='dtoverlay=fbtft,spi0-0,st7789v,dc_pin=25,reset_pin=27,rotate=90,speed=32000000' ;;
  "") LCD_OVERLAY= ;;
  *) echo "    unknown LCD=$LCD (use 1|waveshare32b|st7789v)"; exit 1 ;;
esac
if [[ -n "$LCD_OVERLAY" ]] && ! grep -qxF "$LCD_OVERLAY" "$BOOT_CFG"; then
  cp "$BOOT_CFG" "$BOOT_CFG.bak-lcd"
  # drop a previous pibridge LCD block so the variants can be switched
  sed -i '/^# pibridge: .*LCD/d; /^dtoverlay=fbtft/d' "$BOOT_CFG"
  grep -q '^dtparam=spi=on' "$BOOT_CFG" || printf '\ndtparam=spi=on\n' >> "$BOOT_CFG"
  printf '\n# pibridge: %s\n%s\n' "$LCD_COMMENT" "$LCD_OVERLAY" >> "$BOOT_CFG"
  echo "    LCD overlay added to $BOOT_CFG - reboot to activate"
fi
grep -q '^dtoverlay=fbtft' "$BOOT_CFG" && echo "    LCD overlay present" || echo "    no LCD overlay (LCD=1 to add); lcd-status exits quietly"

echo "==> Sound"
# I2S on GPIO18 (BCLK, pin 12), GPIO19 (LRCLK, pin 35), GPIO21 (DIN, pin 40)
case "${AUDIO:-}" in
  max98357a|hifiberry-dac) AUDIO_OVERLAY="dtoverlay=${AUDIO}" ;;
  "") AUDIO_OVERLAY= ;;
  *) echo "    unknown AUDIO=$AUDIO (use max98357a|hifiberry-dac)"; exit 1 ;;
esac
if [[ -n "$AUDIO_OVERLAY" ]] && ! grep -qxF "$AUDIO_OVERLAY" "$BOOT_CFG"; then
  cp "$BOOT_CFG" "$BOOT_CFG.bak-audio"
  sed -i '/^# pibridge: I2S sound/d; /^dtoverlay=max98357a/d; /^dtoverlay=hifiberry-dac/d' "$BOOT_CFG"
  printf '\n# pibridge: I2S sound\n%s\n' "$AUDIO_OVERLAY" >> "$BOOT_CFG"
  echo "    $AUDIO_OVERLAY added to $BOOT_CFG - reboot to activate"
fi
install -d -m 0755 "$CONF_DIR/sounds"          # own <type>.wav files override the built-in sounds
aplay -l 2>/dev/null | grep -q '^card' && aplay -l | grep '^card' | sed 's/^/    /' \
  || echo "    no ALSA sound card (AUDIO=max98357a to add an I2S amp); announcements stay silent"

echo "==> systemd"
install -m 0644 "$SRC_DIR/tm88-bridge.service" "$SRC_DIR/si-bridge.service" "$SRC_DIR/lcd-status.service" \
  /etc/systemd/system/
systemctl daemon-reload
# ser2net (raw station on TCP 10001) is optional: `systemctl mask ser2net` keeps it off across deploys
SER2NET=ser2net
[[ "$(systemctl is-enabled ser2net 2>/dev/null)" == masked ]] && { SER2NET=; echo "    ser2net masked - skipped"; }
systemctl enable -q tm88-bridge si-bridge $SER2NET lcd-status
systemctl restart tm88-bridge si-bridge $SER2NET lcd-status

echo "==> CUPS (shared queue TM88 -> bridge on 127.0.0.1:9100)"
install -m 0755 -o root -g root "$SRC_DIR/cups/rastertotm88" /usr/lib/cups/filter/
install -d /usr/share/ppd/pibridge
install -m 0644 "$SRC_DIR/cups/tm88v.ppd" /usr/share/ppd/pibridge/
systemctl enable -q --now cups
cupsctl --share-printers --remote-any WebInterface=yes
# drop queues that point straight at the USB printer (would fight the bridge)
for q in $(lpstat -v 2>/dev/null | awk '/usb:\/\// {sub(":", "", $3); print $3}'); do
  echo "    removing direct USB queue $q"; lpadmin -x "$q"
done
lpadmin -p TM88 -E -v socket://127.0.0.1:9100 \
  -P /usr/share/ppd/pibridge/tm88v.ppd \
  -D "Epson TM-T88V" -L "$(hostname)" \
  -o printer-is-shared=true -o printer-error-policy=retry-job
lpadmin -d TM88

echo "==> Check"
sleep 2
lsusb | grep -Ei '04b8|10c4' || echo "    (no Epson / SportIdent device on USB right now)"
ls -l /dev/tm88 /dev/sportident 2>/dev/null || true
systemctl --no-pager --lines=5 status tm88-bridge || true
IP=$(hostname -I | awk '{print $1}')
cat <<EOF

Done.
  Web UI:        http://$IP:8080/
  Raw printer:   $IP:9100   (ESC/POS or plain text; Epson drivers: socket://$IP:9100)
  CUPS / IPP:    ipp://$IP/printers/TM88  (Mac: AirPrint, Windows: http://$IP:631/printers/TM88)
  SportIdent:    $IP:10001  (Mac: mac/si_connect.sh $IP)
  SI -> MeOS:    http://$IP:8081/  (Pi connects to MeOS TCP input)
  Announce:      curl -d type=place -d place=7 http://$IP:8081/api/announce   display: http://$IP:8081/display
  Logs:          journalctl -u tm88-bridge -f
  Config:        $CONF_DIR/tm88.env  (then: systemctl restart tm88-bridge)
EOF
