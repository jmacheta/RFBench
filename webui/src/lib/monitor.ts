/** What the panel and the CSV show of `monitor.status`. */

import {fileStamp} from "./export";
import {formatSI, levelNumber, numberText} from "./format";

export interface MonitorEvent {
  id: number;
  start: string;
  end: string|null; // null while the signal is there
  note?: string;    // an entry without a signal
  x?: number;
  level?: number;
  limit?: number;
  margin?: number;
  count?: number;
}

export interface MonitorStatus {
  stream: string;
  state: "running"|"stopped";
  name: string;
  started: string;
  unit: string;
  threshold: number|null;
  limits: string[];
  hysteresis_db: number;
  hold_s: number;
  sweeps: number;
  problem: string;
  events: MonitorEvent[]; // the newest, oldest first
  total: number;
  dropped: number;
  timeline: {start: string; bin_s : number; margins : (number | null)[]};
}

export type Tone = "pass"|"close"|"fail";

/** As the limit lines: close within 6 dB. */
const close_db = 6;

export const tone = (margin: number): Tone => (margin < 0 ? "fail" : margin < close_db ? "close" : "pass");

export function durationText(seconds: number): string {
  if(seconds < 100) {
    return `${seconds.toFixed(1)} s`;
  }
  if(seconds < 6000) {
    return `${Math.floor(seconds / 60)}:${String(Math.floor(seconds % 60)).padStart(2, "0")}`;
  }
  return `${(seconds / 3600).toFixed(1)} h`;
}

export const seconds = (event: MonitorEvent): number|null => (event.end === null ? null : (Date.parse(event.end) - Date.parse(event.start)) / 1000);

export interface Row {
  id: number;
  time: string;     // local
  duration: string; // "" while it goes on
  note: string;
  frequency: string;
  level: string;
  margin: string;
  x: number|null;
  over: boolean;
}

/** The newest first. */
export function rows(events: MonitorEvent[], unit: string): Row[] {
  return events
      .map((event) => {
        const length = seconds(event);
        const frequency = event.x === undefined ? null : formatSI(event.x, "Hz", 6);
        return {
          id : event.id,
          time : new Date(event.start).toLocaleTimeString([], {hour12 : false}),
          duration : length === null ? "" : durationText(length),
          note : event.note ?? "",
          frequency : frequency === null ? "" : `${frequency.mantissa} ${frequency.unit}`,
          level : event.level === undefined ? "" : levelNumber(event.level, unit),
          margin : event.margin === undefined ? "" : numberText(event.margin.toFixed(1)),
          x : event.x ?? null,
          over : event.end === null,
        };
      })
      .reverse();
}

export interface Bar {
  from: number; // 0..1 of the axis
  to: number;
  tone: Tone;
}

export interface Mark {
  id: number;
  at: number; // 0..1
}

/** The axis holds 60 bins, doubled until the timeline fits, so that it does not move with every sweep. */
export function timeline(status: MonitorStatus): {bars: Bar[]; marks : Mark[]} {
  const {bin_s, margins} = status.timeline;
  const start = Date.parse(status.timeline.start);
  let bins = 60;
  while(bins < margins.length) {
    bins *= 2;
  }
  const bars: Bar[] = [];
  margins.forEach((margin, index) => {
    if(margin === null) {
      return;
    }
    const last = bars[bars.length - 1];
    if(last !== undefined && last.tone === tone(margin) && Math.abs(last.to - index / bins) < 1e-9) {
      last.to = (index + 1) / bins;
    } else {
      bars.push({from : index / bins, to : (index + 1) / bins, tone : tone(margin)});
    }
  });
  const marks = status.events.filter((event) => event.note === undefined)
                    .map((event) => ({id : event.id, at : Math.min(Math.max((Date.parse(event.start) - start) / 1000 / (bins * bin_s), 0), 1)}));
  return {bars, marks};
}

const quoted = (text: string): string => (/[",\n]/.test(text) ? `"${text.replaceAll('"', '""')}"` : text);

/** Times in UTC. */
export function monitorCsv(events: MonitorEvent[], unit: string): string {
  const header = [ "start_utc", "end_utc", "duration_s", "frequency_Hz", `level_${unit}`, `limit_${unit}`, "margin_dB", "sweeps_over", "note" ];
  const lines = events.map(
      (event) => [event.start, event.end ?? "", seconds(event)?.toFixed(3) ?? "", event.x ?? "", event.level ?? "", event.limit ?? "",
                  event.margin?.toFixed(2) ?? "", event.count ?? "", event.note ?? ""]
                     .map((value) => quoted(String(value)))
                     .join(","),
  );
  return [ header.map(quoted).join(","), ...lines, "" ].join("\n");
}

export const monitorCsvName = (device: string, time: string): string => `${device.replace(/[^A-Za-z0-9._-]+/g, "_")}_monitor_${fileStamp(time)}.csv`;
