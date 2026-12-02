# Changelog

What changed in each ug-paneld release, newest first. The same text is built into the daemon: `ug-paneld --changelog` prints it, and the web dashboard shows it when you click the version in the footer. Releases before v1.7.0 are described on the [releases page](https://github.com/Reevoy24/ugreen-idx6011-panel/releases).

## v1.8.0 — unreleased

- **Stalled-fan alarm:** a fan that stops turning while it should (under 100 rpm for 15 s at 20% speed or more) shows in red on the display and in the web dashboard, and its group runs at 100% so the twin fan makes up for it. Logged in the journal; `stall_check=0` turns it off, `stall_simulate=<fan>` shows the alarm without touching a fan.
- **APT repository for Proxmox/Debian:** `apt install ug-paneld` once, then new versions come with `apt upgrade`. See the README.
- ug-paneld and the standalone ug-fand package now refuse to be installed side by side (ug-paneld already includes ug-fand).

## v1.7.9 — 2026-12-01

- **What's new, built in:** after an update the web dashboard shows what changed, once per browser on the first visit. Click the version in the footer to see it again. The text ships inside ug-paneld, so it works without internet.
- **`ug-paneld --changelog`** prints what changed in the installed version (`--changelog all` for every release). The installers print it at the end too.
- New `ug-paneld --version` and `--help`.

## v1.7.8 — 2026-11-07

- **Bay identify works on a plain `ugreen_leds_cli` install** (no LED monitor or `start.sh`): the bay goes back to its previous color and brightness afterwards instead of staying blue.
- **Identify blinks at full brightness** on a plain CLI install. With the LED monitor this needs [leds-v1.2.1-beta1](https://github.com/Reevoy24/ugreen-idx6011-panel/releases/tag/leds-v1.2.1-beta1) or later.
- **New `led_identify_secs`** in `config.json` sets how long Identify blinks (1-3600 seconds, default 10).
- **Equal night window start and end now mean 24 hours**, so the LEDs stay off all day. Before, equal times meant no window at all. Shown as "24 h".
- **Web dashboard:** the Status LEDs switch shows the LEDs as they really are, also during the night window, and every click works. The night window editor keeps unsaved times while the page refreshes.
- `leds_on` in `/api/stats` and `/api/settings` now means the actual LED state. `state.json` keeps the master setting.

## v1.7.7 — 2026-10-25

- **Drive bays in the web dashboard:** the Storage section shows the six front bays with model, size and temperature of each drive, placed by SATA controller and port.
- **Click a bay to blink its LED blue** (needs the front LEDs set up). Also available as `POST /api/leds/identify`.
- Bays behind a SATA controller passed through to a VM read "Passed through to a VM" instead of "Empty".
- TrueNAS: the installer updates a renamed or moved Post-Init entry instead of adding a second one.
- Drives below 1 TB show in GB.

## v1.7.6 — 2026-09-26

- **Fan failsafe fix:** a temperature sensor lost while running now takes the fans to 100%. Before, they stayed at the last speed. Also affects v1.7.5.
- **Pool disk temperatures from a TrueNAS VM** over SNMP (`disk_temp_snmp=<VM IP>` in `/etc/ug-fand/config`), without touching the disks.
- **LED colors in the web dashboard** for power, disks and LAN.
- The Status LEDs switch and night mode work on TrueNAS.

## v1.7.5 — 2026-08-07

- **No more permanent 100% fans with multi-sensor NVMe drives:** NVMe temperature uses the Composite sensor only.
- **No more HDD clicking from temperature polling:** drive temperatures poll on their own slower clock (`disk_interval`, default 30 s). On Unraid they come from `disks.ini` without waking the drives.
- New `cpu_crit` / `sys_crit` keys for the critical-temperature failsafes.
- Releases are built and attested by GitHub Actions.

## v1.7.4 — 2026-07-08

- The keyboard on the external text console keeps working after ug-paneld starts or stops.

## v1.7.3 — 2026-07-06

- The front panel no longer stays black with an external monitor and the non-desktop console tool enabled (regression in v1.7.2).
- From v1.7.2: brightness 0-100 with 0 = off (tap to wake), and `tools/setup-nondesktop-console.sh`.

## v1.7.1 — 2026-06-28

- **GPU usage covers every engine** (render, copy, video, video enhance, compute) and reports the busiest.
- **Pick the drive or pool the Storage widget shows** (`storage_path`, also in the panel and web settings).
- CPU usage counts `steal` time.
- More screen-off timeout presets in the web dashboard.

## v1.7.0 — 2026-06-27

- **Front power button triggers a smart shutdown.** Opt-in `force_shutdown` stops Proxmox VMs and containers gracefully first and force-stops hung ones after `guest_shutdown_timeout`.
- TrueNAS and Unraid: the fan mode and curve survive a reboot, and the built-in wallpapers load again.
- The web dashboard shows the version in the footer.
