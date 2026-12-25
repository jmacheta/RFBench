/**
 * The protocol client: one WebSocket, `hello` first, one promise per request, events and decoded binary frames to
 * subscribers.
 */

import type {
  AclrBand,
  BurstPeriod,
  BurstPoint,
  ExtensionSetting,
  FixtureSetting,
  HarmonicEntry,
  LimitEntry,
  LimitPoint,
  MaskSegment,
  LimitSetting,
  LimitsReport,
  MarkerSetting,
  MeasureHeader,
  MeasurementReadout,
  MeasurementSetting,
  PeakEntry,
  PointFormats,
  PortExtensionSetting,
  Readout,
  RippleBandResult,
  RippleBandSetting,
  RippleReport,
  RippleTableResult,
  RippleTableSetting,
  SpectrumSetting, IqViewSetting,
  StreamSettings,
  TimeDomainFault,
  TimeDomainReadout,
  TimeDomainSetting,
  TimeGateSetting,
  ToiSide,
  TraceEntry,
  TraceSetting,
  TransducerSetting,
  SpurRange,
} from "./measure";

// What the server speaks, by name, each with the source file that sends, reads or offers it; null: the UI does not,
// and coverage_exceptions.ts says why. The coverage test holds these against the names the server's tests write down.

/** The methods of the protocol. */
export const protocol_methods = {
  "calibration.clear": "CalibrationDialog.svelte",
  "calibration.detect": "lib/session.svelte.ts",
  "calibration.kit.delete": "KitEditor.svelte",
  "calibration.kit.list": "ManualCalibration.svelte",
  "calibration.kit.save": "KitEditor.svelte",
  "calibration.level.clear": "LevelDialog.svelte",
  "calibration.level.continue": "LevelDialog.svelte",
  "calibration.level.delete": "LevelDialog.svelte",
  "calibration.level.export": "LevelDialog.svelte",
  "calibration.level.import": "LevelDialog.svelte",
  "calibration.level.list": "LevelDialog.svelte",
  "calibration.level.load": "LevelDialog.svelte",
  "calibration.level.rename": "LevelDialog.svelte",
  "calibration.level.run": "lib/session.svelte.ts",
  "calibration.load": "CalibrationDialog.svelte",
  "calibration.manual.abandon": "ManualCalibration.svelte",
  "calibration.manual.measure": "lib/session.svelte.ts",
  "calibration.manual.solve": "ManualCalibration.svelte",
  "calibration.manual.start": "ManualCalibration.svelte",
  "calibration.run": "lib/session.svelte.ts",
  "calibration.save": "CalibrationDialog.svelte",
  "device.close": "Devices.svelte",
  "device.open": "Devices.svelte",
  "device.read": "lib/session.svelte.ts",
  "device.run": "lib/session.svelte.ts",
  "device.unwatch": null,
  "device.watch": "lib/session.svelte.ts",
  "device.write": "lib/session.svelte.ts",
  "devices.discover": "Devices.svelte",
  "devices.list": "lib/session.svelte.ts",
  hello: "lib/protocol.ts",
  "measure.clear": "lib/measure.svelte.ts",
  "measure.extension.auto": "lib/measure.svelte.ts",
  "measure.fixture.import": "lib/measure.svelte.ts",
  "measure.limit.export": "lib/measure.svelte.ts",
  "measure.limit.import": "lib/measure.svelte.ts",
  "measure.load": "lib/measure.svelte.ts",
  "measure.reset": "lib/measure.svelte.ts",
  "measure.ripple.export": "lib/measure.svelte.ts",
  "measure.ripple.import": "lib/measure.svelte.ts",
  "measure.save": "lib/measure.svelte.ts",
  "measure.set": "lib/measure.svelte.ts",
  "measure.store": "lib/measure.svelte.ts",
  "measure.transducer.export": "lib/measure.svelte.ts",
  "measure.transducer.import": "lib/measure.svelte.ts",
  "operation.cancel": "lib/session.svelte.ts",
  "record.start": "RecordControls.svelte",
  "record.stop": "RecordControls.svelte",
  "recordings.delete": "Recordings.svelte",
  "recordings.list": "Recordings.svelte",
  "spurious.run": "lib/session.svelte.ts",
} satisfies Record<string, string | null>;

/** The events of the protocol. */
export const protocol_events = {
  "calibration.level": "lib/session.svelte.ts",
  "calibration.level.prompt": "lib/session.svelte.ts",
  "calibration.manual": "lib/session.svelte.ts",
  "device.busy": "lib/session.svelte.ts",
  "device.closed": "lib/session.svelte.ts",
  "device.log": "lib/session.svelte.ts",
  "device.opening": "Devices.svelte",
  "device.progress": "lib/session.svelte.ts",
  "device.recording": "lib/session.svelte.ts",
  "device.schema": "lib/session.svelte.ts",
  "device.unresponsive": "lib/session.svelte.ts",
  "device.values": "lib/session.svelte.ts",
  "operation.done": "lib/session.svelte.ts",
  "operation.progress": "lib/session.svelte.ts",
} satisfies Record<string, string | null>;

export type Method = keyof typeof protocol_methods;
export type ServerEvent = keyof typeof protocol_events;

/** The keys of `T` below the path `P`. */
type Below<P extends string, T> = `${P}.${Extract<keyof T, string>}`;

type SettingKey =
  | keyof StreamSettings
  | Below<"traces", TraceSetting>
  | Below<"markers", MarkerSetting>
  | Below<"measurement", MeasurementSetting>
  | "measurement.adjacent.offset"
  | "measurement.adjacent.bandwidth"
  | Below<"measurement.segments", MaskSegment>
  | Below<"measurement.ranges", Pick<SpurRange, "start" | "stop" | "limit">>
  | Below<"limits", LimitSetting>
  | Below<"limits.points", LimitPoint>
  | Below<"ripple", RippleTableSetting>
  | Below<"ripple.bands", RippleBandSetting>
  | Below<"time_domain", TimeDomainSetting>
  | Below<"time_domain.gate", TimeGateSetting>
  | Below<"transducers", TransducerSetting>
  | Below<"port_extension", ExtensionSetting>
  | Below<"port_extension.ports", Omit<PortExtensionSetting, "velocity_factor">> // the UI's own, of its length field
  | Below<"fixtures", FixtureSetting>
  | Below<"spectrum", SpectrumSetting>
  | Below<"iq_view", IqViewSetting>;

/** The fields of `measure.set`. */
export const measure_set_keys: Record<SettingKey, string | null> = {
  delay_aperture: "TracesControls.svelte",
  delay_aperture_unit: "TracesControls.svelte",
  excursion: "MarkersControls.svelte",
  fixtures: "MeasureControls.svelte",
  "fixtures.enabled": "MarkersControls.svelte",
  "fixtures.mode": "MeasureControls.svelte",
  "fixtures.name": "MeasureControls.svelte",
  "fixtures.points": "MeasureControls.svelte",
  "fixtures.port": "MeasureControls.svelte",
  "fixtures.vna_side": "MeasureControls.svelte",
  iq_view: "IqControls.svelte",
  "iq_view.bandwidth": "IqControls.svelte",
  "iq_view.deemphasis": "IqControls.svelte",
  "iq_view.demod": "IqControls.svelte",
  "iq_view.high_pass": "IqControls.svelte",
  "iq_view.low_pass": "IqControls.svelte",
  "iq_view.offset": "IqControls.svelte",
  "iq_view.span": "IqControls.svelte",
  "iq_view.source": "IqControls.svelte",
  limits: "MeasureControls.svelte",
  "limits.channel": "MarkersControls.svelte",
  "limits.format": "MarkersControls.svelte",
  "limits.id": "MarkersControls.svelte",
  "limits.interp": "MeasureControls.svelte",
  "limits.kind": "MarkersControls.svelte",
  "limits.name": "MeasureControls.svelte",
  "limits.points": "MeasureControls.svelte",
  "limits.points.x": "MarkersControls.svelte",
  "limits.points.y": "MarkersControls.svelte",
  "limits.reference": "MarkersControls.svelte",
  "limits.relative": "MarkersControls.svelte",
  "limits.trace_no": "MarkersControls.svelte",
  "limits.unit": "MarkersControls.svelte",
  markers: "MarkersControls.svelte",
  "markers.channel": "MarkersControls.svelte",
  "markers.db": "MarkersControls.svelte",
  "markers.enabled": "MarkersControls.svelte",
  "markers.id": "MarkersControls.svelte",
  "markers.kind": "MarkersControls.svelte",
  "markers.of": "MarkersControls.svelte",
  "markers.reference": "MarkersControls.svelte",
  "markers.trace": "MarkersControls.svelte",
  "markers.trace_no": "MarkersControls.svelte",
  "markers.track": "MarkersControls.svelte",
  "markers.x": "MarkersControls.svelte",
  measurement: "MeasureControls.svelte",
  "measurement.adjacent": "MeasureControls.svelte",
  "measurement.adjacent.bandwidth": "MeasureControls.svelte",
  "measurement.adjacent.offset": "MeasureControls.svelte",
  "measurement.count": "TracesControls.svelte",
  "measurement.db": "MarkersControls.svelte",
  "measurement.db_down": "MeasureControls.svelte",
  "measurement.fundamental": "lib/measure.ts",
  "measurement.gate_start": "lib/measure.ts",
  "measurement.gate_stop": "lib/measure.ts",
  "measurement.id": "MarkersControls.svelte",
  "measurement.length": "MarkersControls.svelte",
  "measurement.mode": "MeasureControls.svelte",
  "measurement.noise_bandwidth": "lib/measure.ts",
  "measurement.noise_offset": "lib/measure.ts",
  "measurement.peaks": "lib/measure.ts",
  "measurement.carrier": "lib/measure.ts",
  "measurement.offsets": "MeasureTableDialog.svelte",
  "measurement.offset_limits": "lib/mask.ts",
  "measurement.sides": "TransmitterControls.svelte",
  "measurement.int_start": "lib/measure.ts",
  "measurement.int_stop": "lib/measure.ts",
  "measurement.reference": "TransmitterControls.svelte",
  "measurement.margin": "lib/measure.ts",
  "measurement.exclude": "lib/measure.ts",
  "measurement.segments": "MeasureTableDialog.svelte",
  "measurement.segments.start": "MeasureTableDialog.svelte",
  "measurement.segments.stop": "MeasureTableDialog.svelte",
  "measurement.segments.side": "MeasureTableDialog.svelte",
  "measurement.segments.dbc": "MeasureTableDialog.svelte",
  "measurement.segments.dbm": "MeasureTableDialog.svelte",
  "measurement.segments.ibw": "MeasureTableDialog.svelte",
  "measurement.ranges": "MeasureTableDialog.svelte",
  "measurement.ranges.start": "MeasureTableDialog.svelte",
  "measurement.ranges.stop": "MeasureTableDialog.svelte",
  "measurement.ranges.limit": "MeasureTableDialog.svelte",
  "measurement.percent": "MeasureControls.svelte",
  "measurement.start": "MeasureControls.svelte",
  "measurement.stop": "MeasureControls.svelte",
  "measurement.threshold": "MeasureControls.svelte",
  "measurement.tone1": "lib/measure.ts",
  "measurement.tone2": "lib/measure.ts",
  "measurement.window": "MeasureControls.svelte",
  memory_math: "TracesControls.svelte",
  port_extension: "MeasureControls.svelte",
  "port_extension.on": "MarkersControls.svelte",
  "port_extension.ports": "MeasureControls.svelte",
  "port_extension.ports.dc_loss": "MeasureControls.svelte",
  "port_extension.ports.delay": "MeasureControls.svelte",
  "port_extension.ports.loss": "MeasureControls.svelte",
  "port_extension.ports.loss_hz": "MeasureControls.svelte",
  ripple: "MeasureControls.svelte",
  "ripple.bands": "MeasureControls.svelte",
  "ripple.bands.f1": "MeasureControls.svelte",
  "ripple.bands.f2": "MeasureControls.svelte",
  "ripple.bands.max": "MeasureControls.svelte",
  "ripple.format": "MarkersControls.svelte",
  "ripple.id": "MarkersControls.svelte",
  "ripple.name": "MeasureControls.svelte",
  "ripple.trace_no": "MarkersControls.svelte",
  smoothing: "TracesControls.svelte",
  spectrum: "MarkersControls.svelte",
  "spectrum.detector": "SpectrumControls.svelte",
  "spectrum.rbw": "SpectrumControls.svelte",
  "spectrum.window": "MeasureControls.svelte",
  stop_on_fail: "MeasureControls.svelte",
  time_domain: "TracesControls.svelte",
  "time_domain.dtf_threshold": "TracesControls.svelte",
  "time_domain.gate": "TracesControls.svelte",
  "time_domain.gate.on": "MarkersControls.svelte",
  "time_domain.gate.shape": "TracesControls.svelte",
  "time_domain.gate.start": "TracesControls.svelte",
  "time_domain.gate.stop": "MeasureControls.svelte",
  "time_domain.gate.type": "MarkersControls.svelte",
  "time_domain.kaiser_beta": "TracesControls.svelte",
  "time_domain.mode": "MeasureControls.svelte",
  "time_domain.points": "MeasureControls.svelte",
  "time_domain.start": "TracesControls.svelte",
  "time_domain.stop": "MeasureControls.svelte",
  "time_domain.velocity_factor": "MeasureControls.svelte",
  "time_domain.window": "MeasureControls.svelte",
  traces: "TracesControls.svelte",
  "traces.count": "TracesControls.svelte",
  "traces.id": "MarkersControls.svelte",
  "traces.math": "TracesControls.svelte",
  "traces.mode": "MeasureControls.svelte",
  "traces.source": "TracesControls.svelte",
  transducers: "MeasureControls.svelte",
  "transducers.enabled": "MarkersControls.svelte",
  "transducers.kind": "MarkersControls.svelte",
  "transducers.name": "MeasureControls.svelte",
  "transducers.points": "MeasureControls.svelte",
};

type ResultKey =
  | keyof MeasureHeader
  | Below<"traces", TraceEntry>
  | Below<"markers", Readout>
  | "markers.y.re"
  | "markers.y.im"
  | Below<"markers.formats", PointFormats>
  | "memory_math.slot"
  | "memory_math.reason"
  | Below<"measurement", MeasurementReadout>
  | Below<"measurement.adjacent", AclrBand>
  | Below<"measurement.harmonics", HarmonicEntry>
  | Below<"measurement.im3_lower", ToiSide>
  | Below<"measurement.im3_upper", ToiSide>
  | Below<"measurement.peaks", PeakEntry>
  | Below<"measurement.curve", PeakEntry>
  | Below<"measurement.noise_points", NonNullable<MeasurementReadout["noise_points"]>[number]>
  | Below<"measurement.segments", NonNullable<MeasurementReadout["segments"]>[number]>
  | Below<"measurement.spurs", NonNullable<MeasurementReadout["spurs"]>[number]>
  | Below<"measurement.on_periods", BurstPeriod>
  | Below<"measurement.rise_points", BurstPoint>
  | Below<"measurement.fall_points", BurstPoint>
  | Below<"limits", LimitsReport>
  | Below<"limits.lines", LimitEntry>
  | Below<"ripple", RippleReport>
  | Below<"ripple.tables", RippleTableResult>
  | Below<"ripple.tables.bands", RippleBandResult>
  | Below<"time_domain", TimeDomainReadout>
  | Below<"time_domain.faults.*", TimeDomainFault>
  | "time_gate.start"
  | "time_gate.stop"
  | "transducers.factors"
  | "transducers.factors.name"
  | "transducers.factors.kind"
  | "transducers.revision"
  | "transducers.warnings"
  | "deembed.warnings";

/** The fields of a frame's `measure` header. */
export const measure_result_keys: Record<ResultKey, string | null> = {
  average_count: "lib/measure.ts",
  count: "TracesControls.svelte",
  deembed: "MeasureControls.svelte",
  "deembed.warnings": "MeasureControls.svelte",
  delay: "MeasureControls.svelte",
  device_trace_mode: "lib/measure.ts",
  limits: "MeasureControls.svelte",
  "limits.lines": "MeasureControls.svelte",
  "limits.lines.id": "MarkersControls.svelte",
  "limits.lines.name": "MeasureControls.svelte",
  "limits.lines.passed": "MeasureControls.svelte",
  "limits.lines.ranges": "lib/measure.ts",
  "limits.lines.reason": "MarkersControls.svelte",
  "limits.lines.unit": "MarkersControls.svelte",
  "limits.lines.worst_margin": "lib/measure.ts",
  "limits.lines.worst_x": "lib/measure.ts",
  "limits.passed": "MeasureControls.svelte",
  markers: "MarkersControls.svelte",
  "markers.bandwidth": "MeasureControls.svelte",
  "markers.channel": "MarkersControls.svelte",
  "markers.dx": "lib/measure.ts",
  "markers.dy": "lib/measure.ts",
  "markers.formats": "lib/measure.ts",
  "markers.formats.b": "lib/measure.ts",
  "markers.formats.delay": "MeasureControls.svelte",
  "markers.formats.g": "lib/measure.ts",
  "markers.formats.im": "lib/measure.ts",
  "markers.formats.logmag": "MeasureControls.svelte",
  "markers.formats.mag": "lib/measure.ts",
  "markers.formats.phase": "VnaPlot.svelte",
  "markers.formats.re": "lib/measure.ts",
  "markers.formats.rl": "lib/measure.ts",
  "markers.formats.swr": "VnaPlot.svelte",
  "markers.formats.unwrap": "VnaPlot.svelte",
  "markers.formats.y_mag": "lib/measure.ts",
  "markers.formats.z_mag": "lib/measure.ts",
  "markers.formats.z_r": "lib/measure.ts",
  "markers.formats.z_x": "lib/measure.ts",
  "markers.found": "MarkersControls.svelte",
  "markers.id": "MarkersControls.svelte",
  "markers.left": "TracePlot.svelte",
  "markers.noise": "MarkersControls.svelte",
  "markers.right": "MarkersControls.svelte",
  "markers.trace": "MarkersControls.svelte",
  "markers.unit": "MarkersControls.svelte",
  "markers.warnings": "MeasureControls.svelte",
  "markers.x": "MarkersControls.svelte",
  "markers.y": "MarkersControls.svelte",
  "markers.y.im": "lib/measure.ts",
  "markers.y.re": "lib/measure.ts",
  measurement: "MeasureControls.svelte",
  "measurement.adjacent": "MeasureControls.svelte",
  "measurement.adjacent.bandwidth": "MeasureControls.svelte",
  "measurement.adjacent.lower_power": "lib/measure.ts",
  "measurement.adjacent.lower_ratio": "lib/measure.ts",
  "measurement.adjacent.offset": "MeasureControls.svelte",
  "measurement.adjacent.upper_power": "lib/measure.ts",
  "measurement.adjacent.upper_ratio": "lib/measure.ts",
  "measurement.carrier": "lib/measure.ts",
  "measurement.centre": "lib/measure.ts",
  "measurement.cn0": "lib/measure.ts",
  "measurement.density": "lib/measure.ts",
  "measurement.duty_cycle": "lib/measure.ts",
  "measurement.fall_points": "lib/measure.ts",
  "measurement.fall_points.level": "MarkersControls.svelte",
  "measurement.fall_points.x": "MarkersControls.svelte",
  "measurement.fall_time": "lib/measure.ts",
  "measurement.frequency": "lib/measure.ts",
  "measurement.fundamental_x": "lib/measure.ts",
  "measurement.harmonics": "lib/measure.ts",
  "measurement.harmonics.level": "MarkersControls.svelte",
  "measurement.harmonics.n": "lib/measure.ts",
  "measurement.harmonics.reason": "MarkersControls.svelte",
  "measurement.harmonics.x": "MarkersControls.svelte",
  "measurement.id": "MarkersControls.svelte",
  "measurement.im3_lower": "lib/measure.ts",
  "measurement.im3_lower.power": "MeasureControls.svelte",
  "measurement.im3_lower.reason": "MarkersControls.svelte",
  "measurement.im3_lower.toi": "lib/measure.ts",
  "measurement.im3_lower.x": "MarkersControls.svelte",
  "measurement.im3_upper": "lib/measure.ts",
  "measurement.im3_upper.power": "MeasureControls.svelte",
  "measurement.im3_upper.reason": "MarkersControls.svelte",
  "measurement.im3_upper.toi": "lib/measure.ts",
  "measurement.im3_upper.x": "MarkersControls.svelte",
  "measurement.lower": "MeasureControls.svelte",
  "measurement.min": "MarkersControls.svelte",
  "measurement.noise": "MarkersControls.svelte",
  "measurement.off_level": "lib/measure.ts",
  "measurement.offset": "MeasureControls.svelte",
  "measurement.on_periods": "lib/measure.ts",
  "measurement.on_periods.end": "lib/measure.ts",
  "measurement.on_periods.start": "lib/measure.ts",
  "measurement.peak": "MarkersControls.svelte",
  "measurement.peaks": "lib/measure.ts",
  "measurement.peaks.x": "MarkersControls.svelte",
  "measurement.peaks.y": "MarkersControls.svelte",
  "measurement.per_metre": "lib/measure.ts",
  "measurement.int_start": "lib/measure.ts",
  "measurement.int_stop": "lib/measure.ts",
  "measurement.jitter_deg": "lib/measure.ts",
  "measurement.jitter_s": "lib/measure.ts",
  "measurement.jitter_at_most": "lib/measure.ts",
  "measurement.noise_points": "lib/measure.ts",
  "measurement.noise_points.offset": "lib/measure.ts",
  "measurement.noise_points.level": "lib/measure.ts",
  "measurement.noise_points.at_most": "lib/measure.ts",
  "measurement.noise_points.reason": "lib/measure.ts",
  "measurement.noise_points.limit": "lib/measure.ts",
  "measurement.noise_points.margin": "lib/measure.ts",
  "measurement.noise_points.passed": "lib/measure.ts",
  "measurement.worst_margin": "lib/measure.ts",
  "measurement.worst_offset": "lib/measure.ts",
  "measurement.curve": "TransmitterControls.svelte",
  "measurement.curve.x": "TransmitterControls.svelte",
  "measurement.curve.y": "TransmitterControls.svelte",
  "measurement.segments": "lib/measure.ts",
  "measurement.segments.x": "lib/measure.ts",
  "measurement.segments.level": "lib/measure.ts",
  "measurement.segments.limit": "lib/measure.ts",
  "measurement.segments.margin": "lib/measure.ts",
  "measurement.segments.passed": "lib/measure.ts",
  "measurement.segments.reason": "lib/measure.ts",
  "measurement.spurs": "lib/measure.ts",
  "measurement.spurs.x": "lib/measure.ts",
  "measurement.spurs.level": "lib/measure.ts",
  "measurement.spurs.limit": "lib/measure.ts",
  "measurement.spurs.margin": "lib/measure.ts",
  "measurement.spurs.range": "lib/measure.ts",
  "measurement.spurs.harmonic": "lib/measure.ts",
  "measurement.found": "lib/measure.ts",
  "measurement.passed": "lib/measure.ts",
  "measurement.period": "lib/measure.ts",
  "measurement.rise_points": "lib/measure.ts",
  "measurement.rise_points.level": "MarkersControls.svelte",
  "measurement.rise_points.x": "MarkersControls.svelte",
  "measurement.rise_time": "lib/measure.ts",
  "measurement.start_loss": "lib/measure.ts",
  "measurement.stop_loss": "lib/measure.ts",
  "measurement.thd_db": "lib/measure.ts",
  "measurement.thd_percent": "lib/measure.ts",
  "measurement.threshold": "MeasureControls.svelte",
  "measurement.tone1_power": "lib/measure.ts",
  "measurement.tone1_x": "lib/measure.ts",
  "measurement.tone2_power": "lib/measure.ts",
  "measurement.tone2_x": "lib/measure.ts",
  "measurement.unit": "MarkersControls.svelte",
  "measurement.upper": "MeasureControls.svelte",
  "measurement.value": "MarkersControls.svelte",
  "measurement.vmax": "lib/measure.ts",
  "measurement.vmin": "lib/measure.ts",
  "measurement.warnings": "MeasureControls.svelte",
  "measurement.width": "MarkersControls.svelte",
  memory_math: "TracesControls.svelte",
  "memory_math.reason": "MarkersControls.svelte",
  "memory_math.slot": "MarkersControls.svelte",
  ripple: "MeasureControls.svelte",
  "ripple.passed": "MeasureControls.svelte",
  "ripple.tables": "MeasureControls.svelte",
  "ripple.tables.bands": "MeasureControls.svelte",
  "ripple.tables.bands.f1": "MeasureControls.svelte",
  "ripple.tables.bands.f2": "MeasureControls.svelte",
  "ripple.tables.bands.max": "MeasureControls.svelte",
  "ripple.tables.bands.measured": "lib/measure.ts",
  "ripple.tables.bands.passed": "MeasureControls.svelte",
  "ripple.tables.bands.reason": "MarkersControls.svelte",
  "ripple.tables.id": "MarkersControls.svelte",
  "ripple.tables.name": "MeasureControls.svelte",
  "ripple.tables.passed": "MeasureControls.svelte",
  "ripple.tables.reason": "MarkersControls.svelte",
  "ripple.tables.unit": "MarkersControls.svelte",
  sweeps: "lib/measure.ts",
  time_domain: "TracesControls.svelte",
  "time_domain.channels": "MarkersControls.svelte",
  "time_domain.distance": "TracesControls.svelte",
  "time_domain.faults": "VnaPlot.svelte",
  "time_domain.faults.*.distance": "TracesControls.svelte",
  "time_domain.faults.*.level_db": "lib/measure.ts",
  "time_domain.mode": "MeasureControls.svelte",
  "time_domain.reason": "MarkersControls.svelte",
  "time_domain.time": "TracesControls.svelte",
  "time_domain.warnings": "MeasureControls.svelte",
  time_gate: "VnaPlot.svelte",
  "time_gate.start": "lib/measure.ts",
  "time_gate.stop": "MeasureControls.svelte",
  trace_mode: "lib/measure.ts",
  traces: "TracesControls.svelte",
  "traces.average_count": "lib/measure.ts",
  "traces.count": "TracesControls.svelte",
  "traces.id": "MarkersControls.svelte",
  "traces.math_reason": "TracesControls.svelte",
  "traces.mode": "MeasureControls.svelte",
  "traces.source": "TracesControls.svelte",
  "traces.sweeps": "lib/measure.ts",
  transducers: "MeasureControls.svelte",
  "transducers.factors": "lib/measure.ts",
  "transducers.factors.kind": "MarkersControls.svelte",
  "transducers.factors.name": "MeasureControls.svelte",
  "transducers.revision": "TraceView.svelte",
  "transducers.warnings": "MeasureControls.svelte",
  unwrap: "VnaPlot.svelte",
};

/** The result of `hello`. */
export interface HelloResult {
  server: string;
  protocol: number;
  client: string;
  run: string; // differs after every start of the server
  plugins: string[];
}

/** The error object of a response. */
export interface ErrorBody {
  code: string;
  message: string;
  target?: string;
}

/** A response error: the call was not carried out. */
export class ProtocolError extends Error {
  readonly code: string;
  readonly target: string | undefined;

  /**
   * @param code the protocol error code
   * @param message the server's message
   * @param target the parameter id the error names, when it has one
   */
  constructor(code: string, message: string, target?: string) {
    super(message);
    this.name = "ProtocolError";
    this.code = code;
    this.target = target;
  }
}

/** An axis of a frame header: a range with a count or explicit points. */
export interface Axis {
  start?: number;
  stop?: number;
  count?: number;
  points?: number[];
  unit?: string;
}

/** One channel of a frame header. */
export interface ChannelSpec {
  id: string;
  unit: string;
  complex: boolean;
}

/** The frame's `input_warning`. */
export interface InputWarning {
  state: "near" | "over";
  level: number; // the frame's highest level, dBm
  max: number; // the device's maximum safe input, dBm
}

/** The JSON header of a binary frame message. */
export interface FrameHeader {
  device: string;
  stream: string;
  sequence: number;
  settings_sequence: number;
  time_start: string;
  time: string;
  device_sweep_count: number | null;
  x: Axis;
  y: Axis | null;
  channels: ChannelSpec[];
  provenance: Record<string, unknown>;
  info: Record<string, unknown>;
  complete: boolean;
  gap: boolean;
  uncalibrated: boolean;
  overload: boolean;
  input_warning?: InputWarning | null;
}

/** One channel's data; a complex channel holds re and im back to back. */
export interface DecodedChannel {
  id: string;
  unit: string;
  complex: boolean;
  values: Float32Array;
}

type HeaderKey = keyof FrameHeader | Below<"x", Axis> | Below<"y", Axis> | Below<"channels", ChannelSpec> | Below<"input_warning", InputWarning>;

/** The fields of a binary frame's JSON header. */
export const frame_header_keys: Record<HeaderKey, string | null> = {
  channels: "TraceView.svelte",
  "channels.complex": "lib/measure.ts",
  "channels.id": "lib/badges.ts",
  "channels.unit": "lib/badges.ts",
  complete: "lib/badges.ts",
  device: "TraceView.svelte",
  device_sweep_count: null,
  gap: "lib/badges.ts",
  info: null,
  input_warning: "lib/badges.ts",
  "input_warning.level": "lib/badges.ts",
  "input_warning.max": "lib/badges.ts",
  "input_warning.state": "lib/badges.ts",
  overload: "lib/badges.ts",
  provenance: "TraceView.svelte",
  sequence: "lib/session.svelte.ts",
  settings_sequence: "TraceView.svelte",
  stream: "TraceView.svelte",
  time: "WaterfallView.svelte",
  time_start: null,
  uncalibrated: "DeviceCard.svelte",
  x: "TraceView.svelte",
  "x.count": "lib/session.svelte.ts",
  "x.points": "lib/plot.ts",
  "x.start": "lib/badges.ts",
  "x.stop": "lib/badges.ts",
  "x.unit": "lib/badges.ts",
  y: "TraceView.svelte",
  "y.count": "lib/plot.ts",
  "y.points": "TraceView.svelte",
  "y.start": "lib/plot.ts",
  "y.stop": "lib/plot.ts",
  "y.unit": "lib/badges.ts",
};

/** A decoded binary frame message. */
export interface DecodedFrame {
  header: FrameHeader;
  channels: DecodedChannel[];
}

/** The number of points an axis holds. */
function axisCount(axis: Axis | undefined): number {
  if (axis === undefined) {
    throw new Error("a frame header has an x axis");
  }
  return axis.count ?? axis.points?.length ?? 0;
}

/**
 * Decodes one binary frame message as the server lays it out: a little-endian uint32 header length, the JSON header,
 * 0–3 zero padding bytes and the channels back to back as float32 little endian.
 *
 * @param buffer the bytes of one binary WebSocket message
 *
 * @return the header and the decoded channels
 */
export function decodeFrame(buffer: ArrayBuffer): DecodedFrame {
  if (buffer.byteLength < 4) {
    throw new Error("a frame message starts with a 4-byte little-endian header length");
  }
  const view = new DataView(buffer);
  const length = view.getUint32(0, true);
  if (4 + length > buffer.byteLength) {
    throw new Error("a frame message holds fewer bytes than its header length names");
  }
  let header: FrameHeader;
  try {
    header = JSON.parse(new TextDecoder().decode(new Uint8Array(buffer, 4, length)));
  } catch {
    throw new Error("a frame header is a JSON object");
  }
  if (!Array.isArray(header.channels) || header.x === undefined) {
    throw new Error("a frame header has channels and an x axis");
  }
  // The padding aligns the data to 4 bytes and is not counted in the header length.
  const pad = (4 - (length % 4)) % 4;
  const xCount = axisCount(header.x);
  const yCount = header.y === null ? 1 : axisCount(header.y);
  let offset = 4 + length + pad;
  const channels: DecodedChannel[] = [];
  for (const spec of header.channels) {
    const count = xCount * yCount;
    const stride = spec.complex ? 8 : 4;
    if (offset + count * stride > buffer.byteLength) {
      throw new Error("a frame holds fewer data bytes than its channels name");
    }
    const values = new Float32Array(count * (spec.complex ? 2 : 1));
    for (let i = 0; i < values.length; ++i) {
      values[i] = view.getFloat32(offset, true);
      offset += 4;
    }
    channels.push({ id: spec.id, unit: spec.unit, complex: spec.complex, values });
  }
  return { header, channels };
}

/** The socket subset the client uses; the browser WebSocket satisfies it and the tests pass a fake. */
export interface ProtocolSocket {
  binaryType: string;
  send(data: string): void;
  close(): void;
  onopen: (() => void) | null;
  onmessage: ((event: { data: unknown }) => void) | null;
  onerror: ((event: unknown) => void) | null;
  onclose: ((event: unknown) => void) | null;
}

/**
 * One debug counter behind `window.__rfb_perf`; the marks measure the browser side of the frame path (decode, plot)
 * and stay off by default.
 *
 * @param name the counter's name
 * @return the counter, or null when the flag is not set
 */
export function perf(name: string): { count: number; total: number; max: number } | null {
  const store = globalThis as { __rfb_perf?: Record<string, { count: number; total: number; max: number }> };
  if (store.__rfb_perf === undefined) {
    return null;
  }
  return (store.__rfb_perf[name] ??= { count: 0, total: 0, max: 0 });
}

/**
 * Adds one measurement to a perf counter.
 *
 * @param counter the counter `perf` returned, null when nothing is measured
 * @param begin `performance.now()` when the measured work began
 */
export function perfDone(counter: { count: number; total: number; max: number } | null, begin: number): void {
  if (counter === null) {
    return;
  }
  const ms = performance.now() - begin;
  counter.count += 1;
  counter.total += ms;
  counter.max = Math.max(counter.max, ms);
}

/** How long the connection may be silent before the page asks for a sign of life; the browser reports no pulled cable. */
export const silence_ms = 5000;
/** How long the server may stay silent after that before the connection counts as lost. */
export const patience_ms = 15000;

/** The WebSocket URL of the server that served the page. */
function defaultUrl(): string {
  const scheme = window.location.protocol === "https:" ? "wss:" : "ws:";
  return `${scheme}//${window.location.host}/ws`;
}

/**
 * One connection to the server: `connect` sends `hello` and resolves with its result, `request` sends one request and
 * resolves with its result or rejects with a {@link ProtocolError}, and events and frames reach the subscribers of
 * {@link on}. A connection that ends after `hello` without `close` is reported once as `"connection.lost"`.
 */
export class ProtocolClient {
  /** The server's name and version, once `hello` answered. */
  server = "";
  #socket: ProtocolSocket | null = null;
  #nextId = 1;
  #pending = new Map<number, { resolve: (value: unknown) => void; reject: (error: Error) => void }>();
  #handlers = new Map<string, Set<(params: unknown) => void>>();
  #heard = 0; // Date.now() of the last message
  #asked: number | null = null; // when a sign of life was asked for; null once a message arrived
  #watchdog: ReturnType<typeof setInterval> | undefined;
  #url: string;
  #factory: (url: string) => ProtocolSocket;

  /**
   * @param url the WebSocket URL; the server that served the page by default
   * @param factory builds the socket; the browser WebSocket by default, a fake in the tests
   */
  constructor(
    url?: string,
    factory: (url: string) => ProtocolSocket = (socketUrl) => {
      // The browser WebSocket carries every member ProtocolSocket uses; its event types are wider than the interface.
      const socket = new WebSocket(socketUrl);
      return socket as unknown as ProtocolSocket;
    },
  ) {
    this.#url = url ?? defaultUrl();
    this.#factory = factory;
  }

  /**
   * Opens the socket and sends `hello`, the first request of a connection.
   *
   * @return the result of `hello`
   */
  connect(): Promise<HelloResult> {
    if (this.#socket !== null) {
      return Promise.reject(new Error("the client is already connected"));
    }
    const socket = this.#factory(this.#url);
    socket.binaryType = "arraybuffer";
    this.#socket = socket;
    let greeted = false;
    return new Promise<HelloResult>((resolve, reject) => {
      const id = this.#nextId++;
      const answered = (value: unknown): void => {
        greeted = true;
        this.#watchdog = setInterval(() => this.#checkLife(ended), 1000);
        this.server = (value as HelloResult).server;
        resolve(value as HelloResult);
      };
      this.#pending.set(id, { resolve: answered, reject });
      socket.onopen = () => {
        socket.send(JSON.stringify({ id, method: "hello", params: { client: "webui", protocol: 2 } }));
      };
      // A message still queued on a socket the client has let go of changes nothing.
      socket.onmessage = (event) => {
        if (this.#socket === socket) {
          this.#heard = Date.now();
          this.#asked = null;
          this.#onMessage(event);
        }
      };
      socket.onerror = () => reject(new Error("the WebSocket could not open"));
      const ended = (): void => {
        if (this.#socket !== socket) {
          return; // `close` let go of it, or its end is known already
        }
        this.#socket = null;
        clearInterval(this.#watchdog);
        this.#failPending(new Error("the connection closed"));
        if (greeted) {
          this.#dispatch("connection.lost", undefined);
        }
      };
      socket.onclose = ended;
    });
  }

  /**
   * Sends one request and answers with its response.
   *
   * @param method the protocol method
   * @param params the method's parameters
   *
   * @return the promise of the result; an error response rejects with a {@link ProtocolError}
   */
  request<T = unknown>(method: Method, params: Record<string, unknown> = {}): Promise<T> {
    const socket = this.#socket;
    if (socket === null) {
      return Promise.reject(new Error("the client is not connected"));
    }
    const id = this.#nextId++;
    return new Promise<T>((resolve, reject) => {
      this.#pending.set(id, { resolve: resolve as (value: unknown) => void, reject });
      socket.send(JSON.stringify({ id, method, params }));
    });
  }

  /**
   * Subscribes to one server event, to `"frame"` for the decoded binary frames or to `"connection.lost"`.
   *
   * @param event the event name, `"frame"` or `"connection.lost"`
   * @param handler receives the event's params, or the {@link DecodedFrame}
   *
   * @return the function that removes the handler again
   */
  on(event: ServerEvent | "frame" | "connection.lost", handler: (params: unknown) => void): () => void {
    let handlers = this.#handlers.get(event);
    if (handlers === undefined) {
      handlers = new Set();
      this.#handlers.set(event, handlers);
    }
    handlers.add(handler);
    return () => {
      handlers.delete(handler);
    };
  }

  /** Closes the connection and fails every request still waiting. */
  close(): void {
    const socket = this.#socket;
    this.#socket = null;
    clearInterval(this.#watchdog);
    this.#failPending(new Error("the client closed"));
    socket?.close();
  }

  /** Asks a silent server for a sign of life, and gives the connection up when none comes. */
  #checkLife(ended: () => void): void {
    const now = Date.now();
    if (this.#asked !== null) {
      // The time since the question, not since the last message: a page that slept asks first.
      if (now - this.#asked >= patience_ms) {
        const socket = this.#socket;
        ended();
        socket?.close();
      }
    } else if (now - this.#heard >= silence_ms) {
      this.#asked = now;
      this.request("devices.list").catch(() => undefined);
    }
  }

  /** Fails every waiting request with one error. */
  #failPending(error: Error): void {
    for (const pending of this.#pending.values()) {
      pending.reject(error);
    }
    this.#pending.clear();
  }

  /** Sends one event or frame to the subscribers of its name; one handler throwing must not stop the others. */
  #dispatch(event: string, params: unknown): void {
    for (const handler of [...(this.#handlers.get(event) ?? [])]) {
      try {
        handler(params);
      } catch (error) {
        console.error(`the handler of "${event}" threw`, error);
      }
    }
  }

  /** Handles one socket message: a response settles its request, an event or frame reaches the subscribers. */
  #onMessage(event: { data: unknown }): void {
    if (typeof event.data === "string") {
      let message: unknown;
      try {
        message = JSON.parse(event.data);
      } catch {
        return;
      }
      if (typeof message !== "object" || message === null) {
        return;
      }
      const record = message as Record<string, unknown>;
      if (typeof record.id === "number") {
        const pending = this.#pending.get(record.id);
        if (pending === undefined) {
          return;
        }
        this.#pending.delete(record.id);
        if (typeof record.error === "object" && record.error !== null) {
          const error = record.error as ErrorBody;
          pending.reject(new ProtocolError(error.code ?? "unknown", error.message ?? "", error.target));
        } else {
          pending.resolve(record.result);
        }
      } else if (typeof record.event === "string") {
        this.#dispatch(record.event, record.params);
      }
      return;
    }
    if (event.data instanceof ArrayBuffer) {
      const counter = perf("decode");
      const begin = counter === null ? 0 : performance.now();
      try {
        this.#dispatch("frame", decodeFrame(event.data));
      } catch {
        // A frame this client cannot decode is dropped; the text messages carry the state.
      }
      perfDone(counter, begin);
    }
  }
}
