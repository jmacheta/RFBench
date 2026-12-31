import type { LevelPoint, LevelState } from "./level";
import type { ManualSession } from "./calibration";
import type { MonitorStatus } from "./monitor";
import type { Jobs, JsonValue, SchemaJson } from "./panel";
import type { DecodedFrame } from "./protocol";
import type { ResponsePoint } from "./response";
import type { RunStatus } from "./run";
import type { DoneEvent, LevelPrompt, RecordingState } from "./session.svelte";

/** What `ProtocolClient.on` hands to a handler, by event. */
export interface EventParams {
  "calibration.level": LevelState & { device: string };
  "calibration.level.prompt": LevelPrompt;
  "calibration.manual": { device: string; session: ManualSession | null; reason?: string };
  "connection.lost": undefined;
  "device.busy": { device: string; busy: boolean; until: string | null; seconds: number | null; note?: string };
  "device.closed": { device: string; reason?: { message: string } | null };
  "device.log": { device: string; level: string; message: string };
  "device.opening": { note?: string };
  "device.progress": { device: string; fraction: number | null; note?: string };
  "device.recording": RecordingState;
  "device.schema": { device: string; schema: SchemaJson; jobs?: Jobs };
  "device.unresponsive": { device: string; since: string | null };
  "device.values": { device: string; values: Record<string, JsonValue> };
  frame: DecodedFrame;
  "monitor.status": { device: string; monitor: MonitorStatus | null };
  "operation.done": DoneEvent;
  "operation.progress": { operation: string; fraction: number | null; note?: string; point?: LevelPoint | ResponsePoint };
  "run.status": { device: string; run: RunStatus | null };
}

/** The events that name their device. */
export type DeviceEvent = { [Name in keyof EventParams]: EventParams[Name] extends { device: string } ? Name : never }[keyof EventParams];
