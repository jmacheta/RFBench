/** What the core offers and the UI deliberately does not, with the reason; coverage.test.ts reads it. */
export const coverage_exceptions: Record<string, string> = {
  "device.unwatch": "a session lives as long as the page: a device out of sight has its streams off through device.watch, and the connection's end unwatches",
  "measure_set.trace_mode": "the older form of traces[0].mode",
  "measure_set.average_count": "the older form of traces[0].count",
  "frame_header.time_start": "the UI shows frames as they come and needs no start time; `time` stamps the exports",
  "frame_header.info": "readings a plugin names itself, without a label or unit to show them with; the status parameters carry what a user reads",
  "frame_header.device_sweep_count": "layer 2 counts the sweeps and the traces show that count",
  "measure_result.measurement.art.limits.margin": "a piece is drawn in the colour of its state; the rows show the margins",
  "monitor.start": "the UI follows",
  "monitor.stop": "the UI follows",
  "monitor.clear": "the UI follows",
  "monitor.events": "the UI follows",
  "monitor.logs": "the UI follows",
  "monitor.delete": "the UI follows",
  "monitor.status": "the UI follows",
};
