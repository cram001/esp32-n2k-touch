# True wind from apparent wind and STW

In automatic source mode, True wind speed and TWA prefer fresh received
true-wind data (PGN 130306). If the requested native value is missing, invalid
or stale, the display calculates it from apparent wind speed/angle and speed
through water (STW, PGN 128259). This supports networks where an i70s calculates
true wind locally but does not send the result to this display.

The apparent speed and angle must come from the same device and reference.
STW uses the existing automatic water-speed source. Every input must be valid
and younger than 30 seconds, matching the existing wind/speed expiry. Received
NA values invalidate the corresponding wind sample immediately. If any input
is unavailable, the display retains its normal unavailable-data dashes.
An explicitly selected true-wind source is never replaced with a calculation.
The source label identifies calculated values as "Calculated: apparent wind + STW".

All calculations use m/s and radians before the existing display unit conversion:
`x = AWS * cos(AWA) - STW`, `y = AWS * sin(AWA)`,
`TWS = hypot(x, y)`, `TWA = atan2(y, x)` normalized to 0–360 degrees.
With zero STW, TWS equals AWS and TWA equals AWA. If TWS is below 0.005 m/s,
TWA is undefined and displays dashes; TWS can still display zero.

These are water-referenced true wind speed and angle relative to the bow.
No heading is required, and SOG/COG are not substituted for STW. This does not
add a compass-referenced true wind direction field or transmit calculated wind
onto the NMEA 2000 network. Existing native wind reference handling is retained.

## Validation

The pinned-library wind test exercises real PGN encoding/decoding through the
source cache and display formatter: all native references, port/starboard,
head/tail wind, zero STW, calm, missing/NA/stale input, source pairing, explicit
selection, native priority and fallback. CI builds the firmware and runs the
test with address/undefined-behavior sanitizers.

On hardware, select automatic sources for True wind speed and TWA. Confirm AWS,
AWA and STW are available, compare with the i70s while stationary and underway,
then check loss of STW/wind and recovery. Different calibration, filtering or
source choices can cause differences from another instrument. Bus capture has
not yet confirmed whether this particular network transmits native true wind.
