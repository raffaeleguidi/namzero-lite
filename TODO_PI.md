# TODO — Pi namzero-lite (22/12)

Promemoria serale attivo (automation `aut_29ca2e75c001R4PZyMRQV5GMl0`, 22/12 19:00 Europe/Rome).

## Da fare appena il Pi è raggiungibile / safe boot

1. Se il Pi è in reboot loop: safe boot dalla SD modificando `cmdline.txt`
   (in `/boot/firmware/cmdline.txt` o `/boot/cmdline.txt`, una sola riga) con:
   `systemd.mask=namzero-lite.service systemd.mask=namzero-web.service systemd.mask=namzero-ble-bridge.service systemd.mask=namzero-wifi.service systemd.mask=cpu-performance.service`
   (oppure `systemd.unit=rescue.target` con console HDMI/tastiera).
2. Raccogliere:
   - `journalctl -b -1 -p err --no-pager | tail -40`
   - `journalctl -b -1 -u namzero-lite --no-pager | tail -60`
   - `vcgencmd get_throttled` (0x0 = niente under-voltage; bit 0/16 = alimentazione)
   - `vcgencmd measure_temp`, `vcgencmd measure_volts`
   - `dmesg | grep -iE 'undervolt|oom|killed'`, `free -h`
3. Config: `/etc/namzero/presets.json` → `"nam": {"full": ...}` deve essere `false`
   (default lite); controllare eventuali preset con `"slim": 1.0` o `>= 0.5`
   (trappola SlimmableContainer: `val < max_value`, quindi 0.5 = full).
   `grep 'amp:'` nei log per la riga `slim 1.00 (A2 Full)`.
4. Se `full` era `true`, rimetterlo `false`; poi togliere i `systemd.mask=...`
   da `cmdline.txt` sulla SD e riavviare normalmente.
5. Verificare versione `0.3.4`:
   `dpkg -l namzero-lite`, `cat /opt/namzero-lite/VERSION`,
   `curl -s http://127.0.0.1:8080/api/ping`, `systemctl cat namzero-web | grep ExecStart`.

## Default A2 verificato nel repo (22/12)

- `config/presets.json`: `"nam": {"full": false}`
- `Config::nam_full = false` (`src/engine/config.h`)
- tutti i 13 preset in `config/presets/*.json`: `"slim": 0.49` (lite)
- attenzione: `/etc/namzero/presets.json` è un conffile, un eventuale `full: true`
  già salvato sul Pi viene conservato dall'upgrade (da verificare in safe boot).
