/**
 * What the core offers and the web UI deliberately does not: the name and the reason. The coverage test fails on a gap
 * without an entry here, on an empty reason and on an entry that no longer names a gap. A method or event is named by
 * its name, a field by its list and path, a parameter or action by its schema fixture and id.
 */
export const coverage_exceptions: Record<string, string> = {
  "calibration.level": "the level calibration's UI comes with its second part",
  "calibration.level.prompt": "the level calibration's UI comes with its second part",
  "calibration.level.run": "the level calibration's UI comes with its second part",
  "calibration.level.continue": "the level calibration's UI comes with its second part",
  "calibration.level.list": "the level calibration's UI comes with its second part",
  "calibration.level.load": "the level calibration's UI comes with its second part",
  "calibration.level.clear": "the level calibration's UI comes with its second part",
  "calibration.level.rename": "the level calibration's UI comes with its second part",
  "calibration.level.delete": "the level calibration's UI comes with its second part",
  "calibration.level.export": "the level calibration's UI comes with its second part",
  "calibration.level.import": "the level calibration's UI comes with its second part",
  "device.unwatch": "a session lives as long as the page: a device out of sight has its streams off through device.watch, and the connection's end unwatches",
  "measure_set.trace_mode": "the older form of traces[0].mode",
  "measure_set.average_count": "the older form of traces[0].count",
  "frame_header.time_start": "the UI shows frames as they come and needs no start time; `time` stamps the exports",
  "frame_header.info": "readings a plugin names itself, without a label or unit to show them with; the status parameters carry what a user reads",
  "frame_header.device_sweep_count": "layer 2 counts the sweeps and the traces show that count",
};
