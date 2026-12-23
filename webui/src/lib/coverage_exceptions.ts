/**
 * What the core offers and the web UI deliberately does not: the name and the reason. The coverage test fails on a gap
 * without an entry here, on an empty reason and on an entry that no longer names a gap. A method or event is named by
 * its name, a field by its list and path, a parameter or action by its schema fixture and id.
 */
export const coverage_exceptions: Record<string, string> = {
  "calibration.detect": "calibration.run detects the ports itself and its result names them; the dialog only runs",
  "device.unwatch": "a session lives as long as the page: a device out of sight has its streams off through device.watch, and the connection's end unwatches",
  "device.log": "the server's log holds the lines; the UI has no log view",
  "measure_set.trace_mode": "the older form of traces[0].mode",
  "measure_set.average_count": "the older form of traces[0].count",
  "measure_result.markers.formats.g": "no readout offers the conductance",
  "measure_result.markers.formats.b": "no readout offers the susceptance",
  "measure_result.markers.formats.y_mag": "no readout offers the admittance magnitude",
  "measure_result.markers.formats.z_mag": "no readout offers the impedance magnitude",
  "measure_result.limits.lines.ranges": "the failing part of a limit line is not marked in the plot; the badge gives the verdict and margin",
  "measure_result.limits.lines.worst_x": "the place of the worst margin is not marked in the plot; the badge gives the margin",
  "frame_header.time_start": "the UI shows frames as they come and needs no start time; `time` stamps the exports",
  "frame_header.info": "readings a plugin names itself, without a label or unit to show them with; the status parameters carry what a user reads",
  "frame_header.device_sweep_count": "layer 2 counts the sweeps and the traces show that count",
};
