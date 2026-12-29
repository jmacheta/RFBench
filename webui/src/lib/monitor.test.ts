import {describe, expect, it} from "vitest";

import {durationText, monitorCsv, type MonitorEvent, type MonitorStatus, rows, timeline, type Tone} from "./monitor";

const events: MonitorEvent[] = [
  {
    id : 1,
    start : "2026-12-29T10:00:00.000000Z",
    end : "2026-12-29T10:00:12.500000Z",
    x : 100e6,
    level : -40.04,
    limit : -60,
    margin : -19.96,
    count : 3
  },
  {id : 2, start : "2026-12-29T10:01:00.000000Z", end : "2026-12-29T10:01:00.000000Z", note : "settings changed"},
  {id : 3, start : "2026-12-29T10:02:00.000000Z", end : null, x : 433.92e6, level : -59.99, limit : -60, margin : -0.01, count : 1},
];

const status = (states: (Tone|null)[], bin_s = 1): MonitorStatus => ({
  stream : "spectrum",
  state : "running",
  name : "a",
  started : events[0].start,
  unit : "dBm",
  threshold : -60,
  limits : [],
  hysteresis_db : 1,
  hold_s : 2,
  sweeps : 1,
  problem : "",
  events,
  total : 3,
  dropped : 0,
  timeline : {start : events[0].start, bin_s, margins : [], states},
});

describe("monitor", () => {
  it("lists the newest first", () => {
    const [open, note, first] = rows(events, "dBm");
    expect(open).toMatchObject({id : 3, duration : "", over : true, frequency : "433.92 MHz", margin : "0.0"});
    expect(note).toMatchObject({note : "settings changed", frequency : "", level : "", margin : ""});
    expect(first).toMatchObject({duration : "12.5 s", frequency : "100 MHz", level : "−40.0", margin : "−20.0"});
  });

  it("writes durations", () => { expect([ durationText(0), durationText(125), durationText(7200) ]).toEqual([ "0.0 s", "2:05", "2.0 h" ]); });

  it("joins the bins of one colour on an axis that doubles", () => {
    expect(timeline(status([ "pass", "pass", "close", "fail", null, "fail" ])).bars).toEqual([
      {from : 0, to : 2 / 60, tone : "pass"},
      {from : 2 / 60, to : 3 / 60, tone : "close"},
      {from : 3 / 60, to : 4 / 60, tone : "fail"},
      {from : 5 / 60, to : 6 / 60, tone : "fail"},
    ]);
    expect(timeline(status(Array(61).fill("pass"))).bars[0].to).toBeCloseTo(61 / 120);
    expect(timeline(status([ "close" ], 2)).marks).toEqual([
      {id : 1, at : 0},
      {id : 3, at : 1},
    ]);
  });

  it("puts UTC into the CSV", () => {
    const csv = monitorCsv(events, "dBm").split("\n");
    expect(csv[0]).toBe("start_utc,end_utc,duration_s,frequency_Hz,level_dBm,limit_dBm,margin_dB,sweeps_over,note");
    expect(csv[1]).toBe("2026-12-29T10:00:00.000000Z,2026-12-29T10:00:12.500000Z,12.500,100000000,-40.04,-60,-19.96,3,");
    expect(csv[3]).toContain(",,,433920000,");
  });
});
