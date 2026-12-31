# Changelog

## 1.6.2

New
- `scripts/check_release.py` and a pre-push hook: refuse to publish personal or development details, also those in old commits and tags.

Changed
- The repository history was rewritten to remove personal details. File contents of earlier versions are the same, but every commit has a new id: clone again.

## 1.6.1

Fixed
- `scripts/device_run.sh` logged 1200 MHz while running overclocked. It now logs the real clock, in MHz.

## 1.6.0

New
- `references/frame_pacing_and_benchmarks.md`: 10 ms sleep ticks, refresh waits, pinning both cores, cheap presenting, same-picture speed-ups, benchmark protocol.
- `references/releases_and_updates.md`: Apps or Ports, musl builds, FAT and power cuts, safe self-updates, release checks.
- `scripts/device_run.sh`: runs a test on the device, detached from SSH, and always restores menu, clock and screen. Tested on a simulated device tree and tried on one Miyoo Mini Plus with Onion 4.3.1-1.
- `templates/onionos/app`: minimal entry for Onion's Apps menu.
- Hardware guidance: writing to Onion's audio service without extra libraries, and clocking sound from the service.
- Guidance from the Kingdom port: crowd-scene costs, rotation around the centre of mass, stale collider caches, clock restoring, box art.

Changed
- `miyoo_get_input()` now also reports a button that was pressed and released since the last call, so quick taps are not lost at low frame rates. Call it once per frame.

## 1.5.0 and earlier

See the commit history.
