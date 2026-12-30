import { plotLevel } from "./readout";
import type { Readout } from "./measure";
import type { Measurement } from "./measurement";
import type { PlotData } from "./plot";

/** What is drawn; the CSV holds all of them. */
export type Quantity = "level" | "phase" | "x" | "measurement";

export interface TrendSeries {
  quantity: Quantity;
  name: string; // the marker's id, or the measurement's label
  unit: string;
  values: number[]; // NaN where it was not found
}

const most_samples = 8192;

/** A sample of each sweep. When full, every second one goes, so a long run keeps its beginning. */
export class Trend {
  times: number[] = []; // ms since 1970
  series: TrendSeries[] = [];
  private skip = 1; // sweeps a sample
  private seen = 0;
  private last = Number.NaN;

  clear(): void {
    this.times = [];
    this.series = [];
    this.skip = 1;
    this.seen = 0;
    this.last = Number.NaN;
  }

  add(time: number, xUnit: string, markers: Readout[], measurement: Measurement | null): void {
    this.sample(time, () => {
      for (const marker of markers.filter((one) => one.found)) {
        this.put("level", marker.id, marker.unit === "" ? "dB" : marker.unit, plotLevel(marker.y));
        if (typeof marker.formats?.phase === "number") {
          this.put("phase", marker.id, "°", marker.formats.phase);
        }
        this.put("x", marker.id, xUnit, marker.x);
      }
      if (measurement !== null) {
        this.put("measurement", measurement.label, measurement.unit, measurement.value);
      }
    });
  }

  addLevels(time: number, levels: { name: string; unit: string; value: number }[]): void {
    this.sample(time, () => levels.forEach((level) => this.put("level", level.name, level.unit, level.value)));
  }

  private sample(time: number, fill: () => void): void {
    // Every tile of the stream hands in the same sweep.
    if (time === this.last) {
      return;
    }
    this.last = time;
    if (this.seen++ % this.skip !== 0) {
      return;
    }
    this.times.push(time);
    fill();
    for (const one of this.series) {
      while (one.values.length < this.times.length) {
        one.values.push(Number.NaN);
      }
    }
    if (this.times.length > most_samples) {
      const half = (list: number[]): number[] => list.filter((_value, index) => index % 2 === 0);
      this.times = half(this.times);
      this.series.forEach((one) => (one.values = half(one.values)));
      this.series = this.series.filter((one) => one.values.some(Number.isFinite));
      this.skip *= 2;
    }
  }

  /** A marker or measurement read in another unit starts a series of its own. */
  private put(quantity: Quantity, name: string, unit: string, value: number | null | undefined): void {
    if (typeof value !== "number" || !Number.isFinite(value)) {
      return;
    }
    let one = this.series.find((entry) => entry.quantity === quantity && entry.name === name && entry.unit === unit);
    if (one === undefined) {
      one = { quantity, name, unit, values: [] };
      this.series.push(one);
    }
    while (one.values.length < this.times.length - 1) {
      one.values.push(Number.NaN);
    }
    one.values.push(value);
  }
}

const windows_s = [10, 20, 60, 120, 300, 600, 1200, 3600, 7200, 14400, 28800, 86400];

/** The time axis grows in steps, so it stands between them. */
export function trendWindow(seconds: number): number {
  return windows_s.find((entry) => entry >= seconds) ?? Math.ceil(seconds / 86400) * 86400;
}

const first = (values: number[]): number => values.find((value) => !Number.isNaN(value)) ?? Number.NaN;

/** Of one quantity, in the unit of the newest series: an axis has one unit. */
function seriesOf(trend: Trend, quantity: Quantity): TrendSeries[] {
  const all = trend.series.filter((one) => one.quantity === quantity);
  return all.filter((one) => one.unit === all.at(-1)!.unit);
}

/** The x of a marker as its distance from the first one; null with nothing to draw. */
export function trendData(trend: Trend, quantity: Quantity): PlotData | null {
  const series = seriesOf(trend, quantity);
  if (series.length === 0 || trend.times.length < 2) {
    return null;
  }
  const seconds = trend.times.map((time) => (time - trend.times[0]) / 1000);
  const end = trendWindow(seconds.at(-1)!);
  const past = end > seconds.at(-1)! ? [end] : [];
  return {
    x: Float64Array.from([...seconds, ...past]),
    xUnit: "s",
    series: series.map((one) => {
      const from = quantity === "x" ? first(one.values) : 0;
      return { id: one.name, unit: one.unit, values: Float64Array.from([...one.values.map((value) => value - from), ...past.map(() => Number.NaN)]) };
    }),
  };
}

export interface TrendFacts {
  name: string;
  unit: string;
  now: number;
  drift: number; // from the first sample
  spread: number; // highest − lowest
}

export function trendFacts(trend: Trend, quantity: Quantity): TrendFacts[] {
  return seriesOf(trend, quantity)
    .map((one) => {
      const values = one.values.filter((value) => !Number.isNaN(value));
      let low = Infinity;
      let high = -Infinity;
      for (const value of values) {
        low = Math.min(low, value);
        high = Math.max(high, value);
      }
      return { name: one.name, unit: one.unit, now: values.at(-1)!, drift: values.at(-1)! - values[0], spread: high - low };
    });
}

export function trendCsv(trend: Trend, about: string[]): string {
  const header = trend.series.map((one) => [one.name, one.quantity === "measurement" ? "" : one.quantity, one.unit].filter((part) => part !== "").join("_").replace("°", "deg"));
  const lines = [...about.map((line) => `# ${line.replace(/[\r\n]+/g, " ")}`), ["time", "elapsed_s", ...header].join(",")];
  trend.times.forEach((time, index) => {
    const cells = trend.series.map((one) => (Number.isNaN(one.values[index]) ? "" : String(+one.values[index].toPrecision(12))));
    lines.push([new Date(time).toISOString(), (time - trend.times[0]) / 1000, ...cells].join(","));
  });
  return `${lines.join("\n")}\n`;
}
