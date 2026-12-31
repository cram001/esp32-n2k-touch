# Configurable data pages

The display supports six user-configurable instrument pages. Each page can be enabled or disabled independently and uses one of four layouts:

- 1 field
- 2 fields
- 4 fields
- 6 fields

Disabled pages are skipped by left/right swipes. At least one page is always kept enabled.
Navigation uses swipes: left/right changes enabled pages, down edits the current
page and up opens Settings. The instrument screen has no bottom Setup or arrow
buttons. Tiles use the released space; the page indicators remain at the bottom.
Only Victron SmartShunt tiles display their source name. NMEA2000 source selection
and identity remain available in the field editor.

Numeric values fit automatically to each tile's measured width and height.
The title stays above the value and the units are centered below it, with space
reserved for a Victron source name or tank-type footer when present. Native
font sizes are preferred on compact tiles; large readouts still scale uniformly
and complete coordinates are fitted together. Long waypoint names can use an
ellipsis. Amber STALE indicates an expired reading; -- / NO DATA indicates an
unavailable reading. No previous rudder pointer is shown for missing or stale
data.

## Brightness recovery

Day and Night brightness each have a 20% minimum. The **−** control stops at
20%; the Settings screen shows the active brightness percentage. Saved values
below 20% are raised to 20% when loaded, without changing other settings.
Defaults remain Day 80% and Night 20%.

Every boot displays the startup screen at 80% brightness, even when saved day or
night brightness is too low to read. The screen instructs:
**TOUCH SCREEN FOR 3 SECONDS TO RESTORE BRIGHTNESS**.
Touch and hold anywhere continuously for three seconds to restore Day 80% and
Night 20%. A confirmation is shown; release to continue. A hold started near the
end of the eight-second boot screen is allowed to finish. Short taps do not reset
brightness. Normal startup applies the saved brightness after the boot screen.

Only the two brightness NVS keys are changed; Wi-Fi, pages, sources, calibration,
theme and SmartShunt settings are retained. If the save fails, visibility is
restored for the current boot and a message offers another hold to retry.
The retry window remains open for eight seconds after releasing the failed hold.
Starting another hold suspends the window until the hold completes. The boot
screen remains readable on the next restart regardless of the saved value.

## Field sources

Each tile stores three pieces of configuration:

1. Source type: NMEA 2000 or Victron BLE.
2. Metric: the value to display.
3. Device: for SmartShunt fields, tap the device-name button and select a configured slot from SELECT VICTRON BLE. Slot numbers distinguish devices with matching names; each tile retains its own selection.

SmartShunt MAC addresses remain internal stable identifiers and are not part of normal field selection.

NMEA2000 device selection is stored separately per field using unique NAME plus
measurement instance/type. GPS fields share one device selection. The device
button opens the source menu; automatic mode sticks to the first source without
alternating or falling back.

## NMEA 2000 metrics

The live decoder supports the original fields below, plus engines, tanks, position,
navigation and environmental sensors documented in
[sources and depth setup](sources-instruments-depth.md):

- Depth — PGN 128267
- Boat speed / speed through water — PGN 128259
- SOG / COG — PGN 129026. Reserved SOG values `0xFFFD`–`0xFFFF` display `--`; a real zero displays `0.0`. An unavailable reading immediately clears the previous value for that source. Invalid COG/reference also displays `--`, independently of SOG.
- Heading — PGN 127250; Units selects True or Magnetic. Conversion uses received
  magnetic variation (127250 or 127258); labels show `deg T` / `deg M`. Missing
  variation shows `--` when conversion is required. COG remains unchanged.
- Apparent wind speed/angle — PGN 130306
- True wind speed/angle — PGN 130306
- Water temperature — PGN 130312 and PGN 130316
- Outside/air temperature — PGN 130312 and PGN 130316
- Trip distance — PGN 128275
- Distance to waypoint — PGN 129284

## SmartShunt metrics

Any configured SmartShunt can be used as a tile source for:

- Voltage
- Current
- State of charge
- Consumed Ah
- Time to go
- Battery temperature when available

## Canonical values and units

Transport layers publish canonical values into the shared instrument cache:

- Distance/depth: metres
- Speed: metres/second
- Angles: radians
- Temperature: kelvin

The UI applies the selected display units when rendering. This avoids modifying NMEA values or coupling unit preferences to the network parser.

Global unit settings currently include:

- Depth: metres / feet
- Temperature: Celsius / Fahrenheit
- Wind speed: knots / km/h / m/s
- Vessel speed: knots / km/h / m/s
- Long distance: nautical miles / kilometres
- Short distance: metres / feet / yards
- Short-distance threshold: default 0.20 NM, adjustable in 0.05 NM increments

Values aged 30 seconds or more show `--`. This also applies to SmartShunt display values; its existing CAN safety cutoff remains five seconds.

Depth shows one decimal in metres or feet. A one-tenth change needs two fresh
sensor observations of the same rounded value; alternating adjacent tenths hold
steady. Changes of two tenths or more show immediately, so a continuing trend
has at most one observed sample of delay. This is display-only: CAN and cached
sensor values retain their original precision. Each page field owns its filter;
source, input reset, depth setup/reference/offset and unit changes reset it.
Invalid depth, readings over 1000 metres and the 30-second timeout immediately
show `--` and clear the filter. A gap of 30 seconds also clears it.
Long distances show one decimal in NM/km; short distances show whole m/ft/yd.
Settings includes a Rotation button that toggles Normal/180 degrees immediately
and saves the choice for reboot. Existing installations default to 180 degrees.
LVGL rotates touch coordinates with the display; no separate touch transform is
applied. A failed save leaves the current orientation unchanged and offers retry.

## MPPT solar metrics

Configure a SmartSolar Instant Readout device in Settings > Victron BLE with its
32-character encryption key. Select that configured slot independently for each
solar tile. Solar V and Solar A are battery-side voltage and charging current;
Solar W is the charger-reported PV input power. These are not panel V/A and W is
not their product. Existing Battery V/A selections work and acquire solar titles
once the device is decoded. The picker restricts new metrics to the detected
record type; before reception both battery and solar choices are available.
MPPT data is display-only and does not use the SmartShunt NMEA2000 bridge.
Cerbo/GX and unsupported BLE record types are excluded from nearby discovery.
Instant Readout must be enabled for discovery; a key is required for values.

## Combined position layout

The Position field uses one latitude line and one longitude line, with the
hemisphere first. In degrees/minutes format it shows, for example:

```
N51 14.34
W124 03.54
```

Minutes round to two decimal places, carrying into degrees at 60.00 minutes.
The two lines are measured and scaled together to fit all page layouts without
additional wrapping. Decimal-degree and degrees/minutes/seconds selections
still apply, with leading hemispheres. Standalone Latitude/Longitude fields
retain their existing precision and trailing hemispheres.

## Local trip log

Open **Settings → Trip Log** to turn logging on or off, choose **STW** (speed
through water, PGN 128259) or **GPS SOG** (speed over ground, PGN 129026), and
**Reset to zero**. STW measures distance through the water; SOG measures
distance over the ground, including the effect of current. Use a numeric
page and select **NMEA 2000 → Speed & log → Trip Log** to show the same
total in a tile. The existing **Trip** field continues to display the trip
distance sent by an external instrument (PGN 128275).

The log starts off by default. It continues to run while you view other
pages or settings, using the selected NMEA input (wired CAN or Wi-Fi).
STW uses automatic instrument selection. SOG follows the shared GPS source
selection. Turning logging off pauses accumulation without clearing it.
Changing the source preserves the total and starts a new measurement interval.
Missing or invalid speed data and gaps of three seconds or more do not add
distance. No other speed type is substituted when the selected type is missing.

The total uses the configured long distance unit (NM or km). The display
restores the saved total, on/off setting and speed source after a reboot.
While distance is changing, it saves at most once a minute. Changing the
log settings, resetting to zero, or switching between wired and Wi-Fi NMEA
input saves immediately. An unexpected power cut can lose up to about a minute
of new distance when storage is working normally. Time spent powered off
never adds distance. An older trip log setting is kept on upgrade; firmware
that did not save distance starts with a zero total.
