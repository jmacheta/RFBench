/**
 * The C++ tests write every plugin's schema in every mode and the names the server speaks into fixtures/; here each of them
 * has a control, or a reason in coverage_exceptions.ts.
 */

import { readdirSync, readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { coverage_exceptions } from "./coverage_exceptions";
import { chips, underMore } from "./groups";
import { demod_modes, demod_results } from "./iq";
import methods from "./fixtures/methods.json";
import { marker_kinds } from "./markers";
import { trace_modes } from "./measure";
import type { SchemaJson } from "./panel";
import { frame_header_keys, measure_result_keys, job_keys, measure_set_keys, protocol_events, protocol_methods } from "./protocol_keys";
import { drawnWhileOff, markerArguments, renderedIn, traceStreams } from "./rendered";
import { effectiveTraces } from "./traces";
import { channelLabel, offersOf } from "./views";

const fixtures = new URL("./fixtures/", import.meta.url);
const read = <T>(name: string): T => JSON.parse(readFileSync(new URL(name, fixtures), "utf8")) as T;

interface Protocol {
  methods: string[];
  events: string[];
  measure_set: string[];
  measure_result: string[];
  frame_header: string[];
  trace_modes: string[];
  marker_kinds: string[];
  measurement_modes: string[];
  demod_modes: string[];
  demod_results: string[];
}

const protocol = read<Protocol>("protocol.json");

/** Without comments, tooltips and labels. */
function source(file: string): string {
  return readFileSync(new URL(`../${file}`, import.meta.url), "utf8").replace(/\/\*[\s\S]*?\*\/|<!--[\s\S]*?-->|(^|\s)\/\/.*$|\b(title|aria-label|placeholder)="[^"]*"/gm, "");
}

// The file the client's record gives for a name must really hold it: a method or event as a string, a field as a word.
const lists = [
  { list: "methods", prefix: "", names: protocol.methods, record: protocol_methods, quoted: true },
  { list: "events", prefix: "", names: protocol.events, record: protocol_events, quoted: true },
  { list: "measure_set", prefix: "measure_set.", names: protocol.measure_set, record: measure_set_keys, quoted: false },
  { list: "measure_result", prefix: "measure_result.", names: protocol.measure_result, record: measure_result_keys, quoted: false },
  { list: "frame_header", prefix: "frame_header.", names: protocol.frame_header, record: frame_header_keys, quoted: false },
];

const schemas = readdirSync(fixtures)
  .filter((file) => file.endsWith(".json") && file !== "protocol.json" && file !== "jobs.json")
  .map((file) => ({ name: file.replace(/\.json$/, ""), schema: read<SchemaJson>(file) }));

// `devices.list` says `plots` by the server's rule; a tile's device list relies on it instead of the schema.
for (const { name, schema } of schemas) {
  const plots = (schema.streams ?? []).some((stream) => (stream.kind ?? "trace") === "trace" || (stream.kind === "reading" && (stream.channels?.length ?? 0) > 0));
  it(`${name} has something to plot exactly when a view takes a stream`, () => expect(offersOf(schema).length > 0).toBe(plots));
}

/** Everything the core offers that no component takes up. */
const gaps = new Set<string>();
for (const { prefix, names, record, quoted } of lists) {
  for (const name of names.filter((entry) => !entry.endsWith(".*"))) {
    const file = (record as Record<string, string | null>)[name] ?? null;
    if (file === null) {
      gaps.add(`${prefix}${name}`);
    } else {
      const word = name.split(".").at(-1)!;
      it(`${prefix}${name} is in ${file}`, () => expect(source(file)).toMatch(quoted ? `"${name}"` : new RegExp(`\\b${word}\\b`)));
    }
  }
}
for (const { name, schema } of schemas) {
  for (const entry of [...(schema.parameters ?? []), ...(schema.actions ?? [])]) {
    if (renderedIn(schema, entry.id) === null) {
      gaps.add(`${name}:${entry.id}`);
    }
  }
  for (const action of schema.actions ?? []) {
    const given = markerArguments(action, 0, 0);
    for (const argument of action.arguments ?? []) {
      // Only the marker actions have a place their arguments come from.
      if (renderedIn(schema, action.id) !== "MarkersControls" || !(argument.id in given)) {
        gaps.add(`${name}:${action.id}(${argument.id})`);
      }
    }
  }
}

describe("the web UI covers the core", () => {
  it("has a schema fixture and the protocol's names", () => {
    expect(schemas.length).toBeGreaterThan(10);
    expect(protocol.methods.length).toBeGreaterThan(10);
  });

  it("has a control, or a reason, for everything the core offers", () => {
    expect([...gaps].filter((name) => !coverage_exceptions[name])).toEqual([]);
  });

  it("keeps no exception without a reason or without a gap", () => {
    expect(Object.entries(coverage_exceptions).filter(([name, reason]) => reason.trim() === "" || !gaps.has(name))).toEqual([]);
  });

  it("takes up every job the server offers", () => {
    const offered = new Set(Object.values(read<Record<string, object>>("jobs.json")).flatMap((jobs) => Object.keys(jobs)));
    expect([...offered].sort()).toEqual(Object.keys(job_keys).sort());
    for (const [job, file] of Object.entries(job_keys)) {
      expect(source(file), job).toMatch(new RegExp(`\\b(jobs|entry)\\.${job}\\b`));
    }
  });

  it("names nothing the server does not speak", () => {
    for (const { list, names, record } of lists) {
      expect(Object.keys(record).filter((name) => !names.includes(name)), list).toEqual([]);
    }
  });

  it("has a row for every channel a stream delivers", () => {
    for (const { name, schema } of schemas) {
      for (const stream of traceStreams(schema)) {
        const rows = effectiveTraces([], stream.channels ?? []).map((trace) => trace.source);
        expect(rows.sort(), `${name}: ${stream.id}`).toEqual([...(stream.channels ?? [])].sort());
      }
    }
  });

  it("names the receiver and the antenna of both of the Lime's traces", () => {
    const { schema } = schemas.find((entry) => entry.name === "soapy_lime_mimo")!;
    const trace = schema.streams!.find((stream) => stream.id === "trace")!;
    expect(trace.channels!.map((channel) => channelLabel(trace, channel))).toEqual(["RX1 · LNAP", "RX2 · LNAP"]);
    for (const id of ["receiver", "antenna", "rx[2].antenna", "rx[2].gain"]) {
      expect(renderedIn(schema, id), id).toBe("Panel");
    }
    for (const id of ["trace[2].mode", "trace[2].detector", "trace[2].average_count"]) {
      expect(renderedIn(schema, id), id).toBe("TracesControls");
    }
  });

  it("switches an off device trace on again", () => {
    for (const { name, schema } of schemas) {
      for (const parameter of schema.parameters ?? []) {
        if (/^trace\[\d+\]\.enabled$/.test(parameter.id)) {
          expect(drawnWhileOff(schema, parameter.id), `${name}: ${parameter.id}`).toBe(true);
        }
      }
    }
  });

  it("offers the server's demodulations and reads out all their numbers", () => {
    expect(demod_modes.map((mode) => mode.id).sort()).toEqual([...protocol.demod_modes].sort());
    expect(Object.keys(demod_results).sort()).toEqual([...protocol.demod_results].sort());
  });

  it("offers the server's trace modes, marker kinds and measurements", () => {
    expect(trace_modes.map((mode) => mode.id).sort()).toEqual([...protocol.trace_modes].sort());
    expect([...marker_kinds].sort()).toEqual([...protocol.marker_kinds].sort());
    // methods.json is what the server sends; a server test keeps it so.
    expect(methods.methods.map((method) => method.id).sort()).toEqual([...protocol.measurement_modes].sort());
  });
});

// A section of expert settings alone would show only that key.
it.each(schemas)("$name has no section of only a More key", ({ schema }) => {
  for (const chip of chips(schema)) {
    const drawn = chip.parameterIds.filter((id) => !schema.parameters?.find((parameter) => parameter.id === id)?.auto_of);
    expect(chip.actionIds.length > 0 || drawn.length === 0 || underMore(schema, chip, drawn).length < drawn.length, chip.id).toBe(true);
  }
});

/** An id two plugins share means the same on both; a client may then write it without knowing the device. */
it("a shared id has one type and one unit", () => {
  const differ = new Set(["receiver.attenuation", "receiver.preamp", "ref_level", "trigger.level"]); // each says its own unit or choices
  const seen = new Map<string, { of: string; kind: string }>();
  const clashes: string[] = [];
  for (const { name, schema } of schemas) {
    const plugin = name.split("_")[0];
    for (const { id, type, unit } of schema.parameters ?? []) {
      const kind = `${type} ${unit ?? ""}`;
      const first = seen.get(id) ?? { of: plugin, kind };
      seen.set(id, first);
      if (first.kind !== kind && first.of !== plugin && !differ.has(id)) {
        clashes.push(`${id}: ${first.of} ${first.kind}, ${plugin} ${kind}`);
      }
    }
  }
  expect(clashes).toEqual([]);
});

describe("the UI knows no device", () => {
  const src = new URL("../", import.meta.url);
  const plugins = readdirSync(new URL("../../../plugins/", import.meta.url)).join("|");
  const address = new RegExp(`["'\x60](${plugins}):["'\x60]|\\b(${plugins}):[A-Za-z0-9]`);

  it("names no plugin's address", () => {
    const files = readdirSync(src, { recursive: true, encoding: "utf8" }).filter((file) => /\.(svelte|ts)$/.test(file) && !/test|fixtures/.test(file));
    expect(files.filter((file) => address.test(readFileSync(new URL(file, src), "utf8")))).toEqual([]);
  });
});
