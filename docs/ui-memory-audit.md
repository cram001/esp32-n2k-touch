# UI and memory optimization audit

Baseline: main at `a964e6794f81cd97b1f2c26eaf45dff7d75d45af` (PR #34).
[Successful baseline PlatformIO build](https://github.com/cram001/esp32-n2k-touch/actions/runs/47414226708):
63,612 / 327,680 bytes linked RAM (19.4%); 1,916,799 / 6,291,456 bytes flash (30.5%).
These are linker-size metrics, not real-time free heap or fragmentation.

Measured on firmware commit `29b4e0b` in both the [branch build](https://github.com/cram001/esp32-n2k-touch/actions/runs/53034715042) and [PR build](https://github.com/cram001/esp32-n2k-touch/actions/runs/53034734938):

| Metric | Baseline | Optimized | Change |
| --- | ---: | ---: | ---: |
| Linked RAM | 63,612 B | 63,428 B | -184 B (-0.29%) |
| Flash | 1,916,799 B | 2,137,907 B | +221,108 B (+11.53%) |

Both builds completed successfully, including host regressions, actual LVGL and NMEA2000 tests, OTA partition/image integrity, and artifact packaging. Both baseline and optimized builds used Espressif32 9.0.0, ESP-IDF 6.1.1 and Xtensa toolchain 15.2.0+20251204. Restoring calls to previously unreachable OTA code likely explains much of the flash increase; no isolated link-map attribution was performed. Flash remains 34.0% of the 6 MB application slot. Runtime heap savings are unmeasured until hardware testing.

## Allocation audit and decisions

- LVGL 9.5 uses the C allocator; ESP-IDF already prefers internal RAM for
  allocations below 128 bytes and supports PSRAM for larger allocations. Do not
  globally redirect LVGL malloc: DMA buffers, draw buffers, task stacks and
  transport allocations have hardware/driver constraints.
- Existing source/navigation tables, graph history, custom tile labels and OTA
  upload buffers already use explicit PSRAM. No changes to their allocation
  capability masks, Wi-Fi buffers, BLE scanning, CAN queues or task stacks.
- The 36-entry depth smoothing table now uses the existing checked PSRAM
  allocation helper. If unavailable, depth readings remain available with the
  existing three-second stale rule, but cross-sample smoothing is lost.
- Reuse shared styles for buttons/cards. Create rudder graphics only for tiles
  that use them (retain for reuse), and defer Units and BLE settings/discovery
  screens to their first visit. The data grid, shared keyboard and core setup
  screens remain allocated at boot. First-visit allocations still require heap
  headroom; unlike static size, the benefit must be measured on the board.
- Avoid hidden data-page rendering while settings are active; graph sampling
  and trip logging continue independently. Avoid rewriting unchanged live tile
  label strings. Compact layouts use existing native Montserrat fonts when
  suitable, avoiding temporary transform layers; retain scaling for large
  readouts and exceptionally long numeric strings. No additional font files.
- Correct day-mode page-header contrast and reserve title/unit/source areas.
  Rudder uses a 32px angle and explicit endpoints; wider tiles have 20px
  endpoint labels. Show amber STALE and hide old readings/markers; NO DATA
  indicates unavailable values. Depth graph gaps follow the existing 3s rule.
- Minimum brightness is 20% both when loading NVS and saving; old values
  below 20% are clamped. Settings show current mode and percentage and no
  longer reapply network settings for backlight/theme adjustments.
- Main contained maintenance OTA service and callbacks, but no construction
  or navigation to its screen. Settings now exposes those existing HTTPS and
  120-second local upload controls. Shared keyboard remains LVGL-task-owned;
  no change to OTA authentication, pause/resume, rollback, or endpoints.

## Validation

Run the existing PlatformIO Build workflow (host tests, ESP32 firmware, LVGL
keyboard test, real NMEA library tests, OTA partition/integrity and packaging).
Updated existing host tests cover all persisted brightness byte values, four
tile dimensions, missing/stale/fresh state and fit bounds.

Hardware checklist (both wired CAN and W2K-1, with Victron BLE and Wi-Fi):
- Compare serial startup logs, "Boot screen released", "Runtime (60s)" and
  first-visit screen logs. Record internal 8-bit free/largest/minimum and
  PSRAM free, before/after 30 minutes of live traffic and repeated navigation.
- Check 1/2/4/6 tiles, graph pages, signed rudder values at and beyond ±45°,
  longest coordinates/waypoint names, all labels and day/night/rotation.
- Disconnect/reconnect sources; verify stale-to-fresh and missing indicators,
  3s depth expiry, graph gaps, and local trip logging during settings visits.
- Verify all settings/pickers, keyboard focus and BLE discovery first opens
  with radios active. Check old 10% NVS brightness loads at 20%, dimming
  stops at 20%, and boot recovery still works.
- Test both authenticated local maintenance OTA and HTTPS update on a spare
  or USB-recoverable board: cancellation/timeout, resume of CAN/BLE, valid
  upload/reboot/rollback. Confirm no maintenance listener during normal use.
