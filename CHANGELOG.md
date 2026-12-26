# Changelog

What changed in each ug-paneld release, newest first. The same text is built into the daemon: `ug-paneld --changelog` prints it, and the web dashboard shows it when you click the version in the footer. Releases before v1.7.0 are described on the [releases page](https://github.com/Reevoy24/ugreen-idx6011-panel/releases).

## v1.8.0 — unreleased

- **Stalled-fan alarm:** a fan that stops turning while it should (under 100 rpm for 15 s at 20% speed or more) shows in red on the display and in the web dashboard, and its group runs at 100% so the twin fan makes up for it. Logged in the journal; `stall_check=0` turns it off, `stall_simulate=<fan>` shows the alarm without touching a fan.
- **APT repository for Proxmox/Debian:** `apt install ug-paneld` once, then new versions come with `apt upgrade`. See the README.
- ug-paneld and the standalone ug-fand package now refuse to be installed side by side (ug-paneld already includes ug-fand).
- **Fixed: changing the fan mode could delete settings.** The config was cut off after 64 lines, and the one shipped since v1.7.6 is longer: a mode change on the display or in the web dashboard removed the fan curves at its end (in v1.8.0-beta1 also `disk_temp_snmp`), and edited curves were not saved. If you changed curves or set `disk_temp_snmp`, check `/etc/ug-fand/config` (TrueNAS/Unraid: `fand-config` in the install directory) and enter them again if they are missing.
- **Fixed: closing the web dashboard while it was loading could end ug-fand or ug-paneld.** On TrueNAS and Unraid nothing restarted them, so the fans stayed at their last speed.
- **TrueNAS/Unraid: ug-fand starts again by itself if it crashes** (`ug-fand --supervise`, used by the start scripts). On Proxmox systemd already does this.
- **Fixed: a fan daemon that died looked alive.** The display and web dashboard kept showing its last values; now they show none.
- **Fixed: `apt upgrade` stopped to ask about `/etc/ug-fand/config`** once the fan mode or a curve had been changed. The upgrade now leaves that file alone.
- **A service you disabled stays disabled when you upgrade.** This works from this version on: this upgrade itself still enables `ug-paneld` and `ug-fand` once more.
- **Fixed: two fan mode changes within a second** could leave the fans in the first one.
- **Fixed: the display and the web dashboard setting the backlight at the same moment** could send a wrong value to the controller.
- **TrueNAS/Unraid:** a wallpaper uploaded in the web dashboard survives a reboot.
- The power LED keeps the color you picked when the LEDs are switched on again (Proxmox).
- A negative `backlight_timeout` now means never instead of switching the screen off at once.
- **Fixed again: the front panel staying black** with an external monitor connected and `setup-nondesktop-console.sh` in use. The fix from v1.7.3 was missing in v1.7.5 to v1.8.0-beta1.
- **OPNsense:** an unreachable firewall no longer freezes the display, and an empty answer no longer crashes ug-paneld.
- The standalone ug-fand installer for TrueNAS updates its Post-Init entry when you install to another directory.
- ug-fand runs only once: a second one waits up to 20 s for the first to stop, then gives up. It also answers `--version` and `--help` and rejects unknown options (thanks @deiviest).
- The TrueNAS and Unraid uninstallers stop the bundled ug-fand too.
- **Web dashboard:** passwords may contain letters like ü or €, cancelling the password prompt no longer says "Saved", and the language no longer jumps back for a moment. It also says when the fan daemon is not running. More of it is translated into Spanish, French, Portuguese and Indonesian.
- **Display settings:** a screen-off time under a minute shows in seconds instead of "0 min", and brightness and screen-off time follow changes made in the web dashboard.
- **LED setup on Proxmox** now builds a fixed, reviewed commit of the LED driver instead of the newest one.
- **`setup-nondesktop-console.sh`** works on Proxmox systems that boot through GRUB with `proxmox-boot-tool`, and `--uninstall` no longer needs the panel to be detected.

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
