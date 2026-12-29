# Calibration

## Network analyzer (SOLT)

The chip on a tile says when data is uncalibrated, and the card shows the calibration (`SOLT 1,2`, `no calibration`).
Open the calibration from the Calibration section of the device card. Set the frequency range, points, IF bandwidth and
level first: the calibration is made with them.

One port gives SOL (open, short, load), two or more give SOLT (with a through between each pair). RFBench does the math,
so it works with any VNA it drives. Outside the calibrated span the data stays raw.

### With a LibreCAL

1. Open the LibreCAL, connect its ports to the VNA ports and wait until its temperature is stable.
2. In the dialog, leave the ports on *auto* (or assign them), then *Detect ports* or *Start*.
3. It measures every standard by itself and activates the result.

You can override an unstable temperature, choose another coefficient set of the module, and abort at any time. The module
ends with all ports off and the VNA with its settings back. If one of them does not take a setting back, you are told.

### With a mechanical kit

Choose a manual calibration, the ports and a kit per port (male and female ports have their own standards). Connect each
standard when the dialog shows it and measure it, in any order and as often as you like, then solve. Closing the page does
not end it. Changing start, stop, points, IF bandwidth, level or averaging does.

Two-port options:

- **Unknown through:** any reciprocal adapter instead of a known through.
- **TRL:** short, through and a line that is longer than the through. Give the delay difference; points where the line is
  within 20 degrees of a multiple of 180 degrees are not calibrated.

*Edit kits* holds your standards: delay, loss, impedance and capacitance or inductance polynomials as printed on a kit, or
a Touchstone file of the measured standard. A standard you leave out counts as ideal.

### Save and load

*Save* downloads the calibration file, and the server also keeps it for the VNA's serial number, so *Load* without a file
brings it back. A file of another VNA is refused unless you force it. A calibration ends when the device is closed.
If the level differs from the calibration's, the label says so.

## Moving the reference plane

In the Measure section of an S-parameter stream:

- **Port extension:** a delay and a loss per port. *Auto* takes both from an open or a short at the end of the cable. A
  cable longer than the sweep can resolve gives a wrong delay without a warning: use more points (smaller step).
- **De-embedding:** remove (or add) a two-port described by a `.s2p` file, per port. The list is applied from the VNA
  inwards. It needs all four S-parameters, or one reflection alone.
- **Reference impedance:** recompute for a system other than 50 ohm.

These apply to your page only and do not change the calibration.

## Level calibration of a receiver

A receiver that reads dBFS (an SDR) can be calibrated to dBm against a signal generator. In the Amplitude section choose
*Calibrate*. The dialog asks for:

1. the source: a generator that RFBench controls, one you set by hand, or a saved file;
2. the connection: the cable or attenuator loss in between, the frequency range, and a check that the tone arrives. The
   level at the receiver input stays at -20 dBm or lower;
3. progress: the receiver is measured over frequency and over its gains;
4. the result, saved under a name you choose.

The curve holds for one receiver channel and antenna. Calibrate the others into the same name. The calibration you used
last is loaded when the device opens. The dialog also renames, deletes, imports and exports calibrations.

Levels then read in dBm and tiles say **calibrated**. Where the frequency or gain is outside what was measured, they say
**dBFS: outside calibration** and stay in dBFS; nothing is extrapolated. Between measured points a sharp feature can be
read wrongly. On a LimeSDR's LNAW input between about 170 and 300 MHz, calibrate at the gain you will measure with. A
recording keeps the name of the calibration that was active at its start.

## Response of a device under test

The Response section of a receiver steps a generator over frequency or level and draws the level, or the gain over level
with the 1 dB compression point. *Set as reference* shows later runs against this one, which normalizes away cables.
