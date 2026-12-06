// The GUI: the instrument list, control, the spectrum settings with their applied values, the device settings, the live trace, markers,
// peaks, measurements, limit lines and reference traces.
import { Engine, RpcError, type Limits, type Settings, type Trace } from "./api.ts";
import { addMarker, describeMarkers, describePeak, removeMarker, type MarkerSpec, type MarkerType, type Peak } from "./markers.ts";
import {
  describeAllowed,
  describeOutputs,
  formatValue,
  isEditable,
  parseSetting,
  type SettingDescriptor,
  type SettingValue,
  type SourceState,
} from "./settings.ts";
import {
  describeLimit,
  describeMeasurement,
  measurementBands,
  nextLabel,
  parseLimitPoints,
  type LimitSpec,
  type MeasurementSpec,
  type MeasurementType,
} from "./measure.ts";
import { axisRange, drawPlot, formatFrequency, frequencyAtX, isInPlot, parseNumber, pointSpacing, unitName, type Overlays } from "./plot.ts";

interface Controller {
  session: string;
  client: string;
  role: string;
  remote: boolean;
}

interface OpenInstrument {
  id: string;
  address: string;
  state: string;
  controller: Controller | null;
  capabilities: string[];
}

const element = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;
const settingInputs = [...document.querySelectorAll<HTMLInputElement | HTMLSelectElement>("[data-setting]")];
const canvas = element<HTMLCanvasElement>("plot");
const context = canvas.getContext("2d") as CanvasRenderingContext2D;

let engine: Engine | undefined;
let instruments: OpenInstrument[] = [];
let selected: OpenInstrument | undefined;
let limits: Limits = { settable: [] };
let applied: Settings = {};
let deviceSettings: SettingDescriptor[] = [];
let deviceValues = new Map<string, SettingValue | undefined>(); // by name, as the device has them
let subscription: string | undefined;
let latest: Trace | undefined;
let changed = true; // the plot needs drawing
const arrivals: number[] = []; // times of the traces of the last second, for the rate
const markerLists = new Map<string, MarkerSpec[]>(); // by instrument ID; the engine keeps the same lists for this session
const measurementLists = new Map<string, MeasurementSpec[]>(); // by instrument ID, as the engine keeps them for this session
const limitLists = new Map<string, LimitSpec[]>();
interface Reference {
  start_hz: number;
  stop_hz: number;
  levels: number[];
}
const referenceTraces = new Map<string, Map<string, Reference>>(); // by instrument ID and name
const sources = new Map<string, SourceState>(); // by instrument ID, for the instruments with a signal source
let sourceLimits: { level_dbm?: { min: number; max: number }; frequency_hz?: { min: number; max: number }; max_level_dbm?: number } = {};
let peaksBusy = false; // a markers.peaks request is waiting
let lastPeaksAt = 0;
const peaksIntervalMs = 500;

// Shows a message for a while; an error stays longer.
function show(text: string, isError = false): void {
  const item = document.createElement("li");
  item.textContent = text;
  item.className = isError ? "error" : "";
  element("messages").append(item);
  setTimeout(() => item.remove(), isError ? 10000 : 4000);
}

// Runs an action of the user and shows its error.
async function attempt(action: () => Promise<void>): Promise<void> {
  try {
    await action();
  } catch (error) {
    const detail = error instanceof RpcError && error.data !== undefined ? ` ${JSON.stringify(error.data)}` : "";
    show(`${error instanceof Error ? error.message : String(error)}${detail}`, true);
  }
}

// Reads the token from the link rfb serve printed, keeps it for this tab and removes it from the address bar.
function takeToken(): string | null {
  const fromLink = new URLSearchParams(location.hash.slice(1)).get("token");
  if (fromLink !== null) {
    sessionStorage.setItem("token", fromLink);
    history.replaceState(null, "", location.pathname + location.search);
  }
  return sessionStorage.getItem("token");
}

function isController(): boolean {
  return selected?.controller?.session === engine?.session;
}

function describeController(controller: Controller | null): string {
  if (controller === null) {
    return "nobody";
  }
  if (controller.session === engine?.session) {
    return "this GUI";
  }
  return `${controller.client} (${controller.session}, ${controller.role}${controller.remote ? ", another machine" : ""})`;
}

// Writes an applied value with its unit.
function formatSetting(name: string): string {
  const value = applied[name];
  if (value === undefined) {
    return "–";
  }
  if (typeof value !== "number") {
    return String(value);
  }
  if (name.endsWith("_hz")) {
    return formatFrequency(value);
  }
  return name.endsWith("_db") ? `${value} dB` : String(value);
}

function rangeText(name: string): string {
  const range = limits[name as keyof Limits] as { min: number; max: number } | undefined;
  if (name === "rbw_hz" && limits.rbw_values !== undefined) {
    return `one of ${limits.rbw_values.map(formatFrequency).join(", ")}`;
  }
  if (name === "points" && limits.points_values !== undefined) {
    return `one of ${limits.points_values.join(", ")}`;
  }
  if (range === undefined || typeof range !== "object" || !("min" in range)) {
    return "";
  }
  return name.endsWith("_hz") ? `${formatFrequency(range.min)} – ${formatFrequency(range.max)}` : `${range.min} – ${range.max}`;
}

function renderInstruments(): void {
  const list = element("instruments");
  list.replaceChildren(
    ...instruments.map((instrument) => {
      const item = document.createElement("li");
      item.className = instrument.id === selected?.id ? "selected" : "";
      const name = document.createElement("span");
      name.textContent = `${instrument.id} ${instrument.address}`;
      const view = document.createElement("button");
      view.type = "button";
      view.textContent = instrument.id === selected?.id ? "shown" : "Show";
      view.disabled = instrument.id === selected?.id;
      view.onclick = () => void attempt(() => select(instrument.id));
      item.append(name, view);
      return item;
    }),
  );
  if (instruments.length === 0) {
    list.innerHTML = '<li class="muted">none</li>';
  }
}

// Shows the RF ON indicator and the signal source panel of the shown instrument.
function renderSources(): void {
  const text = describeOutputs(sources);
  element("rf-on").hidden = text === "";
  element("rf-on").textContent = `RF ON · ${text}`;
  const state = selected === undefined ? undefined : sources.get(selected.id);
  element("source").hidden = selected?.capabilities.includes("signal_source.v1") !== true;
  const badge = element("source-state");
  badge.textContent = state?.output_on === true ? "RF ON" : "off";
  badge.className = state?.output_on === true ? "on" : "muted";
  element("applied-source-frequency").textContent = state?.frequency_hz === undefined ? "–" : formatFrequency(state.frequency_hz);
  element("applied-source-level").textContent = state?.level_dbm === undefined ? "–" : `${state.level_dbm.toFixed(1)} dBm`;
  element<HTMLButtonElement>("source-on").disabled = !isController();
  element<HTMLButtonElement>("source-off").disabled = !isController();
  const level = sourceLimits.level_dbm;
  element("source-limits").textContent =
    level === undefined ? "" : `level ${level.min} to ${level.max} dBm, safety limit ${String(sourceLimits.max_level_dbm ?? "–")} dBm`;
}

// Reads the source settings of an instrument; a source in another mode is off.
async function loadSource(id: string): Promise<void> {
  const { applied: state } = await (engine as Engine)
    .call<{ applied: SourceState }>("source.settings", { id })
    .catch(() => ({ applied: { output_on: false } }));
  const known = sources.get(id);
  sources.set(id, { ...known, ...state });
  renderSources();
}

// Sends the source panel's frequency and level with the output switch.
async function configureSource(on: boolean): Promise<void> {
  if (selected === undefined) {
    return;
  }
  const settings: Record<string, number | boolean> = { output_on: on };
  if (on) {
    settings.frequency_hz = parseNumber(element<HTMLInputElement>("source-frequency").value);
    settings.level_dbm = Number(element<HTMLInputElement>("source-level").value);
    if (Number.isNaN(settings.frequency_hz) || Number.isNaN(settings.level_dbm)) {
      throw new Error("the frequency or the level is no number");
    }
  }
  const { applied: state } = await (engine as Engine).call<{ applied: SourceState }>("source.configure", { id: selected.id, settings });
  sources.set(selected.id, state);
  renderSources();
}

function renderInstrument(): void {
  element("instrument").hidden = selected === undefined;
  element("spectrum").hidden = selected === undefined;
  renderSources();
  if (selected === undefined) {
    element("device-settings").hidden = true;
    return;
  }
  element("instrument-name").textContent = `${selected.id} · ${selected.address}`;
  element("state").textContent = selected.state;
  element("controller").textContent = describeController(selected.controller);
  element<HTMLButtonElement>("take").disabled = isController();
  element<HTMLButtonElement>("release").disabled = !isController();
  element<HTMLButtonElement>("close").disabled = !isController();
  for (const input of settingInputs) {
    const name = input.dataset.setting as string;
    input.disabled = !isController() || !limits.settable.includes(name);
    input.title = limits.settable.includes(name) ? rangeText(name) : "the instrument does not have this setting";
  }
  renderApplied();
  renderDeviceValues();
}

function renderApplied(): void {
  for (const name of ["center_hz", "span_hz", "points", "rbw_hz", "detector", "trace_mode", "average_count", "attenuation_db"]) {
    const auto = name.replace(/_(hz|db)$/, "_auto");
    element(`applied-${name}`).textContent = formatSetting(name) + (applied[auto] === true ? " (auto)" : "");
    const automatic = auto === name ? null : (document.getElementById(auto) as HTMLInputElement | null);
    if (automatic !== null) {
      automatic.checked = applied[auto] === true; // a switch is as the instrument has it: a value given turns it off
      const input = element<HTMLInputElement>(name);
      if (automatic.checked && document.activeElement !== input && applied[name] !== undefined) {
        input.value = inputText(name, applied[name]); // an automatic value shows what the instrument chose
      }
    }
  }
}

// Builds the device settings panel from the descriptors: a control per setting, enabled for the controller, and the applied value.
function renderDeviceSettings(): void {
  element("device-settings").hidden = deviceSettings.length === 0;
  element("device-settings-note").hidden = !deviceSettings.some((descriptor) => descriptor.output);
  const body = element("device-settings-table").querySelector("tbody") as HTMLElement;
  body.replaceChildren(
    ...deviceSettings.map((descriptor) => {
      const row = document.createElement("tr");
      row.dataset.name = descriptor.name;
      const label = document.createElement("th");
      label.textContent = descriptor.label;
      label.title = `${descriptor.name}: ${descriptor.help}`;
      const request = document.createElement("td");
      const shown = document.createElement("td");
      shown.className = "applied";
      if (!descriptor.read_only) {
        request.append(settingControl(descriptor));
      }
      row.append(label, request, shown);
      return row;
    }),
  );
  renderDeviceValues();
}

// Makes the control of one setting; it applies its value when the user changes it.
function settingControl(descriptor: SettingDescriptor): HTMLElement {
  let control: HTMLInputElement | HTMLSelectElement;
  if (descriptor.type === "choice") {
    control = document.createElement("select");
    control.append(...(descriptor.choices ?? []).map((choice) => new Option(choice)));
  } else {
    control = document.createElement("input");
    control.type = descriptor.type === "bool" ? "checkbox" : "text";
  }
  control.dataset.name = descriptor.name;
  control.title = descriptor.output ? "an output: it goes off when control changes" : describeAllowed(descriptor);
  control.onchange = () => void attempt(() => setDeviceSetting(descriptor, control));
  return control;
}

// Writes the applied values and enables the controls the user may change.
function renderDeviceValues(): void {
  for (const row of element("device-settings-table").querySelectorAll<HTMLElement>("tbody tr")) {
    const descriptor = deviceSettings.find((each) => each.name === row.dataset.name) as SettingDescriptor;
    const value = deviceValues.get(descriptor.name);
    (row.querySelector(".applied") as HTMLElement).textContent = formatValue(descriptor, value);
    const control = row.querySelector<HTMLInputElement | HTMLSelectElement>("[data-name]");
    if (control !== null) {
      control.disabled = !isEditable(descriptor, isController());
      if (value !== undefined && document.activeElement !== control) {
        if (control instanceof HTMLInputElement && control.type === "checkbox") {
          control.checked = value === true;
        } else {
          control.value = descriptor.type === "number" || descriptor.type === "integer" ? formatValue({ ...descriptor, unit: "" }, value) : String(value);
        }
      }
    }
  }
}

// Reads the descriptors and values of the shown instrument; an instrument without the capability has none.
async function loadDeviceSettings(id: string): Promise<void> {
  const client = engine as Engine;
  deviceSettings = [];
  deviceValues = new Map();
  renderDeviceSettings(); // the rows of the instrument shown before go while the new ones are read
  if (selected?.capabilities.includes("device_settings.v1") === true) {
    deviceSettings = (await client.call<{ settings: SettingDescriptor[] }>("settings.describe", { id })).settings;
    await Promise.all(
      deviceSettings.map(async (descriptor) => {
        const { value } = await client.call<{ value?: SettingValue }>("settings.get", { id, name: descriptor.name }).catch(() => ({ value: undefined }));
        deviceValues.set(descriptor.name, value);
      }),
    );
  }
  renderDeviceSettings();
}

// Sends the value of one control and shows what the device took.
async function setDeviceSetting(descriptor: SettingDescriptor, control: HTMLInputElement | HTMLSelectElement): Promise<void> {
  if (selected === undefined) {
    return;
  }
  let value: SettingValue;
  if (control instanceof HTMLInputElement && control.type === "checkbox") {
    value = control.checked;
  } else if (descriptor.type === "number" || descriptor.type === "integer") {
    const parsed = parseSetting(descriptor, control.value);
    if (parsed instanceof Error) {
      renderDeviceValues();
      throw parsed;
    }
    value = parsed;
  } else {
    value = control.value;
  }
  const { applied: took } = await (engine as Engine).call<{ applied?: SettingValue }>("settings.set", { id: selected.id, name: descriptor.name, value });
  deviceValues.set(descriptor.name, took);
  control.blur();
  renderDeviceValues();
}

// Writes an applied value as an input takes it back: a frequency with its suffix.
function inputText(name: string, value: number | boolean | string): string {
  return typeof value === "number" && name.endsWith("_hz") ? formatFrequency(value).replace(" ", "").replace(/Hz$/, "") : String(value);
}

// Fills the inputs with the applied settings when an instrument is shown; afterwards they keep what the user asked for.
function fillInputs(): void {
  for (const input of settingInputs) {
    const value = applied[input.dataset.setting as string];
    if (value === undefined) {
      continue;
    }
    if (input instanceof HTMLInputElement && input.type === "checkbox") {
      input.checked = value === true;
    } else {
      input.value = inputText(input.id, value);
    }
  }
}

// The unit of the levels: the latest trace's, else the one the instrument's traces will have.
function levelUnit(): string {
  return latest?.header.unit ?? limits.unit ?? "dbm";
}

function renderMeta(): void {
  if (latest === undefined) {
    element("meta").textContent = subscription === undefined ? "" : "waiting for a trace…";
    return;
  }
  const { header } = latest;
  const parts = [
    `${header.points} points`,
    typeof header.applied.rbw_hz === "number" ? `RBW ${formatFrequency(header.applied.rbw_hz)}` : "",
    header.enbw_hz === undefined ? "" : `ENBW ${formatFrequency(header.enbw_hz)}`,
    `${unitName(header.unit)}, calibration ${header.calibration}` + (header.level_accuracy_db === undefined ? "" : ` ±${header.level_accuracy_db} dB`),
    header.sweep_time_s === undefined ? "" : `${header.unit === "dbfs" ? "acquisition" : "sweep"} ${(header.sweep_time_s * 1e3).toFixed(1)} ms`,
    `${arrivals.length} traces/s`,
    `#${header.sequence}`,
  ].filter((part) => part !== "");
  const flags = header.flags.map((flag) => {
    const span = document.createElement("span");
    span.className = "flag";
    span.textContent = ` · ${flag.toUpperCase()}`;
    return span;
  });
  element("meta").replaceChildren(parts.join(" · "), ...flags);
}

async function refreshInstruments(): Promise<void> {
  if (engine === undefined) {
    return;
  }
  instruments = (await engine.call<{ instruments: OpenInstrument[] }>("instruments.list")).instruments;
  selected = instruments.find((instrument) => instrument.id === selected?.id);
  for (const id of sources.keys()) {
    if (!instruments.some((instrument) => instrument.id === id)) {
      sources.delete(id);
    }
  }
  await Promise.all(instruments.filter((instrument) => instrument.capabilities.includes("signal_source.v1") && !sources.has(instrument.id)).map((instrument) => loadSource(instrument.id)));
  renderInstruments();
  renderInstrument();
}

async function discover(): Promise<void> {
  if (engine === undefined) {
    return;
  }
  const list = element("devices");
  list.innerHTML = '<li class="muted">discovering…</li>';
  const { devices } = await engine.call<{ devices: { address: string; label: string }[] }>("instruments.discover");
  list.replaceChildren(
    ...devices.map((device) => {
      const item = document.createElement("li");
      const name = document.createElement("span");
      name.textContent = device.label === "" ? device.address : `${device.label}`;
      name.title = device.address;
      const open = document.createElement("button");
      open.type = "button";
      open.textContent = "Open";
      open.onclick = () => void attempt(() => openInstrument(device.address));
      item.append(name, open);
      return item;
    }),
  );
  if (devices.length === 0) {
    list.innerHTML = '<li class="muted">none found</li>';
  }
}

async function openInstrument(address: string): Promise<void> {
  const { id } = await (engine as Engine).call<{ id: string }>("instrument.open", { address });
  await refreshInstruments();
  await select(id);
}

// Shows an instrument: its limits, settings and live trace.
async function select(id: string): Promise<void> {
  const client = engine as Engine;
  if (subscription !== undefined) {
    const previous = subscription;
    subscription = undefined;
    await client.call("spectrum.unsubscribe", { subscription: previous }).catch(() => {}); // it may have ended already
  }
  selected = instruments.find((instrument) => instrument.id === id);
  latest = undefined;
  changed = true;
  element("peak-table").querySelector("tbody")?.replaceChildren();
  renderMarkerList();
  renderMeasurementList();
  renderLimitList();
  renderReferences();
  limits = await client.call<Limits>("spectrum.limits", { id });
  element<HTMLSelectElement>("detector").replaceChildren(...(limits.detectors ?? []).map((name) => new Option(name)));
  element<HTMLSelectElement>("trace_mode").replaceChildren(...(limits.trace_modes ?? []).map((name) => new Option(name)));
  sourceLimits = selected?.capabilities.includes("signal_source.v1") === true ? await client.call("source.limits", { id }) : {};
  // a device whose modes exclude each other answers wrong_mode for the spectrum while it is a generator
  const spectrumActive = await client
    .call<{ applied: Settings }>("spectrum.settings", { id })
    .then((result) => {
      applied = result.applied;
      return true;
    })
    .catch((error: unknown) => {
      if (error instanceof RpcError && error.code === 1010) {
        applied = {};
        return false;
      }
      throw error;
    });
  fillInputs();
  await loadDeviceSettings(id);
  renderInstruments();
  renderInstrument();
  if (spectrumActive) {
    subscription = (await client.call<{ subscription: string }>("spectrum.subscribe", { id, max_rate_hz: 30 })).subscription;
  }
  renderMeta();
}

// Sends one changed setting and shows what the instrument applied.
async function configure(input: HTMLInputElement | HTMLSelectElement): Promise<void> {
  if (selected === undefined) {
    return;
  }
  const name = input.dataset.setting as string;
  let value: number | boolean | string = input.value;
  if (input instanceof HTMLInputElement && input.type === "checkbox") {
    value = input.checked;
  } else if (input instanceof HTMLInputElement) {
    value = parseNumber(input.value);
    if (Number.isNaN(value)) {
      throw new Error(`'${input.value}' is no number; suffixes k, M and G are allowed`);
    }
  }
  const result = await (engine as Engine).call<{ applied: Settings }>("spectrum.configure", { id: selected.id, settings: { [name]: value } });
  applied = result.applied;
  renderApplied();
}

function markers(): MarkerSpec[] {
  return markerLists.get(selected?.id ?? "") ?? [];
}

// Builds the marker table and the reference choice for the shown instrument; the values come with the traces.
function renderMarkerList(): void {
  element("markers").hidden = selected === undefined;
  element("peaks").hidden = selected === undefined;
  const body = element("marker-table").querySelector("tbody") as HTMLElement;
  body.replaceChildren(
    ...markers().map((marker) => {
      const row = document.createElement("tr");
      row.dataset.name = marker.name;
      const remove = document.createElement("button");
      remove.type = "button";
      remove.textContent = "×";
      remove.title = `remove ${marker.name}`;
      remove.onclick = () => void attempt(() => setMarkers(removeMarker(markers(), marker.name)));
      const cells = [marker.name, marker.type.replace("_", " "), "", "", ""].map((text) => {
        const cell = document.createElement("td");
        cell.textContent = text;
        return cell;
      });
      const last = document.createElement("td");
      last.append(remove);
      row.append(...cells, last);
      return row;
    }),
  );
  const reference = element<HTMLSelectElement>("marker-reference");
  const chosen = reference.value;
  reference.replaceChildren(...markers().map((marker) => new Option(marker.name)));
  reference.value = markers().some((marker) => marker.name === chosen) ? chosen : (markers().at(-1)?.name ?? "");
  element<HTMLButtonElement>("add-next-peak").disabled = markers().length === 0;
  updateMarkerValues();
}

// Writes the values of the latest trace into the marker table.
function updateMarkerValues(): void {
  const rows = describeMarkers(markers(), latest?.header.markers ?? [], levelUnit(), pointSpacing(latest?.header));
  const body = element("marker-table").querySelector("tbody") as HTMLElement;
  rows.forEach((row, index) => {
    const cells = body.children[index]?.children;
    if (cells !== undefined) {
      (cells[2] as HTMLElement).textContent = row.frequency;
      (cells[3] as HTMLElement).textContent = row.level_text;
      (cells[4] as HTMLElement).textContent = row.delta;
    }
  });
}

// Replaces the markers of the shown instrument; the list is kept only when the engine accepts it.
async function setMarkers(list: MarkerSpec[]): Promise<void> {
  if (selected === undefined) {
    return;
  }
  await (engine as Engine).call("markers.set", { id: selected.id, markers: list });
  markerLists.set(selected.id, list);
  renderMarkerList();
  changed = true;
}

async function addMarkerOf(type: MarkerType, frequencyHz?: number): Promise<void> {
  const reference = element<HTMLSelectElement>("marker-reference").value;
  const list = addMarker(markers(), type, frequencyHz, reference === "" ? undefined : reference);
  if (list === markers()) {
    throw new Error("add a marker first: this one refers to another");
  }
  await setMarkers(list);
}

function measurementList(): MeasurementSpec[] {
  return measurementLists.get(selected?.id ?? "") ?? [];
}

function limitList(): LimitSpec[] {
  return limitLists.get(selected?.id ?? "") ?? [];
}

function references(): Map<string, Reference> {
  const id = selected?.id ?? "";
  if (!referenceTraces.has(id)) {
    referenceTraces.set(id, new Map());
  }
  return referenceTraces.get(id) as Map<string, Reference>;
}

// Builds the rows of a table of named items, each with cells for its texts and a button that removes it.
function namedRows(table: string, names: string[], texts: (name: string) => string[], remove: (name: string) => Promise<void>): void {
  (element(table).querySelector("tbody") as HTMLElement).replaceChildren(
    ...names.map((name) => {
      const row = document.createElement("tr");
      const cells = texts(name).map((text) => {
        const cell = document.createElement("td");
        cell.textContent = text;
        return cell;
      });
      const button = document.createElement("button");
      button.type = "button";
      button.textContent = "×";
      button.title = `remove ${name}`;
      button.onclick = () => void attempt(() => remove(name));
      const last = document.createElement("td");
      last.append(button);
      row.append(...cells, last);
      return row;
    }),
  );
}

function renderMeasurementList(): void {
  element("measurements").hidden = selected === undefined;
  namedRows(
    "measurement-table",
    measurementList().map((spec) => spec.name),
    (name) => [name, ""],
    (name) => setMeasurements(measurementList().filter((spec) => spec.name !== name)),
  );
  updateMeasurementValues();
}

// Writes the values of the latest trace into the measurement and limit tables.
function updateMeasurementValues(): void {
  const rows = element("measurement-table").querySelectorAll("tbody tr");
  measurementList().forEach((spec, index) => {
    const value = latest?.header.measurements?.find((each) => each.name === spec.name);
    const cell = rows[index]?.children[1] as HTMLElement | undefined;
    if (cell !== undefined) {
      cell.textContent = describeMeasurement(spec, value, levelUnit());
    }
  });
  const limitRows = element("limit-table").querySelectorAll("tbody tr");
  limitList().forEach((spec, index) => {
    const value = latest?.header.limits?.find((each) => each.name === spec.name);
    const cell = limitRows[index]?.children[1] as HTMLElement | undefined;
    if (cell !== undefined) {
      cell.textContent = describeLimit(value);
      cell.className = value?.pass === false ? "fail" : "";
    }
  });
}

async function setMeasurements(list: MeasurementSpec[]): Promise<void> {
  if (selected === undefined) {
    return;
  }
  await (engine as Engine).call("measurements.set", { id: selected.id, measurements: list });
  measurementLists.set(selected.id, list);
  renderMeasurementList();
  changed = true;
}

// Adds a measurement from the panel's fields; a field left empty is left out, and the engine says what a measurement still needs.
async function addMeasurement(): Promise<void> {
  const type = element<HTMLSelectElement>("measurement-type").value as MeasurementType;
  const spec: MeasurementSpec = { name: nextLabel({ channel_power: "C", obw: "O", snr: "S" }[type], measurementList().map((each) => each.name)), type };
  const fields: [string, keyof MeasurementSpec, MeasurementType[]][] = [
    ["measurement-center", "center_hz", ["channel_power", "obw", "snr"]],
    ["measurement-bandwidth", "bandwidth_hz", ["channel_power", "obw", "snr"]],
    ["measurement-percent", "percent", ["obw"]],
    ["measurement-x-db", "x_db", ["obw"]],
    ["measurement-noise", "noise_hz", ["snr"]],
    ["measurement-noise-bandwidth", "noise_bandwidth_hz", ["snr"]],
  ];
  for (const [id, key, types] of fields) {
    const value = parseNumber(element<HTMLInputElement>(id).value);
    if (types.includes(type) && !Number.isNaN(value)) {
      (spec as unknown as Record<string, number>)[key] = value;
    }
  }
  await setMeasurements([...measurementList(), spec]);
}

function renderLimitList(): void {
  element("limit-lines").hidden = selected === undefined;
  namedRows(
    "limit-table",
    limitList().map((spec) => spec.name),
    (name) => [`${name} (${limitList().find((spec) => spec.name === name)?.type ?? ""})`, ""],
    (name) => setLimits(limitList().filter((spec) => spec.name !== name)),
  );
  updateMeasurementValues();
}

async function setLimits(list: LimitSpec[]): Promise<void> {
  if (selected === undefined) {
    return;
  }
  await (engine as Engine).call("limits.set", { id: selected.id, limits: list });
  limitLists.set(selected.id, list);
  renderLimitList();
  changed = true;
}

async function addLimit(): Promise<void> {
  const points = parseLimitPoints(element<HTMLInputElement>("limit-points").value);
  if (points instanceof Error) {
    throw points;
  }
  const type = element<HTMLSelectElement>("limit-type").value as LimitSpec["type"];
  await setLimits([...limitList(), { name: nextLabel("L", limitList().map((spec) => spec.name)), type, points }]);
}

function renderReferences(): void {
  element("references").hidden = selected === undefined;
  const shown = element<HTMLSelectElement>("reference-shown");
  const chosen = shown.value;
  shown.replaceChildren(new Option("none", ""), ...[...references().keys()].map((name) => new Option(name)));
  shown.value = references().has(chosen) ? chosen : "";
}

// Keeps the latest trace as a reference in the engine and shows it.
async function storeReference(): Promise<void> {
  if (selected === undefined) {
    return;
  }
  const name = nextLabel("R", [...references().keys()]);
  const { trace } = await (engine as Engine).call<{ trace: Reference }>("references.store", { id: selected.id, name });
  references().set(name, { start_hz: trace.start_hz, stop_hz: trace.stop_hz, levels: trace.levels });
  renderReferences();
  element<HTMLSelectElement>("reference-shown").value = name;
  await applyMath();
}

// Sets the trace math: the shown reference subtracted when the difference is on, and the offset.
async function applyMath(): Promise<void> {
  if (selected === undefined) {
    return;
  }
  const reference = element<HTMLSelectElement>("reference-shown").value;
  const difference = element<HTMLInputElement>("difference");
  if (difference.checked && reference === "") {
    difference.checked = false;
    throw new Error("choose a reference to subtract");
  }
  const offset = parseNumber(element<HTMLInputElement>("math-offset").value);
  await (engine as Engine).call("trace_math.set", { id: selected.id, reference: difference.checked ? reference : "", offset_db: Number.isNaN(offset) ? 0 : offset });
  changed = true;
}

// What the plot draws over the latest trace for the shown instrument.
function overlays(): Overlays {
  const header = latest?.header;
  const shown = references().get(element<HTMLSelectElement>("reference-shown").value);
  const result: Overlays = {
    bands: measurementList().flatMap((spec) => measurementBands(spec, header?.measurements?.find((each) => each.name === spec.name), header?.enbw_hz)),
    limits: limitList().map((spec) => {
      const value = header?.limits?.find((each) => each.name === spec.name);
      return value === undefined ? { spec } : { spec, value };
    }),
  };
  if (shown !== undefined && header?.math?.reference === undefined) {
    result.reference = shown; // a difference view shows the result alone
  }
  return result;
}

// Asks for the peaks of the latest trace, at most twice a second, and shows them.
async function refreshPeaks(): Promise<void> {
  if (selected === undefined || peaksBusy || performance.now() - lastPeaksAt < peaksIntervalMs) {
    return;
  }
  peaksBusy = true;
  lastPeaksAt = performance.now();
  const id = selected.id;
  const params: Record<string, unknown> = { id, count: 10 };
  const excursion = parseNumber(element<HTMLInputElement>("excursion").value);
  const threshold = parseNumber(element<HTMLInputElement>("threshold").value);
  if (!Number.isNaN(excursion) && excursion >= 0) {
    params.excursion_db = excursion;
  }
  if (!Number.isNaN(threshold)) {
    params.threshold = threshold;
  }
  try {
    const { peaks } = await (engine as Engine).call<{ peaks: Peak[] }>("markers.peaks", params);
    if (selected?.id === id) {
      renderPeaks(peaks);
    }
  } finally {
    peaksBusy = false;
  }
}

function renderPeaks(peaks: Peak[]): void {
  const body = element("peak-table").querySelector("tbody") as HTMLElement;
  const unit = levelUnit();
  if (body.children.length !== peaks.length) {
    body.replaceChildren(
      ...peaks.map(() => {
        const row = document.createElement("tr");
        row.className = "peak";
        row.title = "add a marker here";
        row.append(document.createElement("td"), document.createElement("td"), document.createElement("td"));
        return row;
      }),
    );
  }
  peaks.forEach((peak, index) => {
    const row = body.children[index] as HTMLElement;
    const text = describePeak(peak, unit, pointSpacing(latest?.header));
    row.dataset.frequency = String(peak.frequency_hz);
    (row.children[0] as HTMLElement).textContent = String(index + 1);
    (row.children[1] as HTMLElement).textContent = text.frequency;
    (row.children[2] as HTMLElement).textContent = text.level;
  });
}

function onNotification(method: string, params: Record<string, unknown>): void {
  const id = params.id as string | undefined;
  switch (method) {
    case "instruments.changed":
      void attempt(refreshInstruments);
      if (params.opened === false && id !== undefined) {
        markerLists.delete(id);
        measurementLists.delete(id);
        limitLists.delete(id);
        referenceTraces.delete(id);
      }
      if (params.opened === false && id === selected?.id) {
        show(`${id} was closed`);
      }
      break;
    case "instrument.state": {
      const instrument = instruments.find((each) => each.id === id);
      if (instrument !== undefined) {
        instrument.state = params.state as string;
        renderInstruments();
        renderInstrument();
      }
      if (id === selected?.id && params.state !== "open" && params.state !== "busy" && params.state !== "sweeping") {
        show(`${id} is ${String(params.state)}${params.message === undefined ? "" : `: ${String(params.message)}`}`, true);
      }
      break;
    }
    case "control.changed": {
      const instrument = instruments.find((each) => each.id === id);
      if (instrument !== undefined) {
        const had = instrument.id === selected?.id && isController();
        instrument.controller = params.controller as Controller | null;
        if (had && !isController()) {
          show(`control of ${String(id)} went to ${describeController(instrument.controller)}`, true);
        }
        renderInstrument();
      }
      break;
    }
    case "settings.changed":
      if (id === selected?.id && typeof params.name === "string") {
        deviceValues.set(params.name, params.value as SettingValue | undefined);
        renderDeviceValues();
      }
      break;
    case "instrument.settings_changed":
      if (id === selected?.id) {
        applied = params.applied as Settings;
        renderApplied();
      }
      break;
    case "source.changed":
      if (id !== undefined) {
        sources.set(id, { ...sources.get(id), ...(params.applied as SourceState) });
        renderSources();
        if (id === selected?.id) {
          void attempt(() => loadDeviceSettings(id)); // an output among the device settings may have gone off too
        }
      }
      break;
    case "instrument.mode_changed":
      if (id !== undefined && id === selected?.id && (params.capabilities as string[]).includes("spectrum.v1") && subscription === undefined) {
        void attempt(() => select(id)); // the analyzer is back: its trace comes live again
      }
      break;
    case "subscription.ended":
      if (params.subscription === subscription) {
        subscription = undefined;
        show(`the live trace of ${selected?.id ?? "the instrument"} ended: ${String(params.reason)}`, true); // the subscription is the selected instrument's
        renderMeta();
      }
      break;
    default:
      break;
  }
}

function onTrace(trace: Trace): void {
  if (trace.header.subscription !== subscription) {
    return; // sent before an unsubscribe took effect
  }
  latest = trace;
  changed = true;
  const now = performance.now();
  arrivals.push(now);
  while (arrivals[0] !== undefined && arrivals[0] < now - 1000) {
    arrivals.shift();
  }
  // the trace says what it was taken with, also after another client changed the settings
  applied = { ...applied, ...trace.header.applied };
  renderApplied();
  renderMeta();
  updateMarkerValues();
  updateMeasurementValues();
  void attempt(refreshPeaks);
}

function draw(): void {
  if (changed) {
    changed = false;
    const ratio = devicePixelRatio;
    const width = canvas.clientWidth;
    const height = canvas.clientHeight;
    if (canvas.width !== Math.round(width * ratio) || canvas.height !== Math.round(height * ratio)) {
      canvas.width = Math.round(width * ratio);
      canvas.height = Math.round(height * ratio);
    }
    context.setTransform(ratio, 0, 0, ratio, 0, 0);
    const view = {
      referenceLevel: Number(element<HTMLInputElement>("reference").value),
      scaleDb: Math.max(Number(element<HTMLInputElement>("scale").value), 0.1),
      unit: levelUnit(),
    };
    drawPlot(context, width, height, latest, view, describeMarkers(markers(), latest?.header.markers ?? [], levelUnit(), pointSpacing(latest?.header)), overlays());
  }
  requestAnimationFrame(draw);
}

async function start(): Promise<void> {
  const token = takeToken();
  if (token === null) {
    element("connection").textContent = "no token: open the link that rfb serve prints";
    return;
  }
  const scheme = location.protocol === "https:" ? "wss" : "ws";
  engine = await Engine.connect(`${scheme}://${location.host}/api`, token);
  element("connection").textContent = `connected, session ${engine.session}`;
  engine.onNotification = onNotification;
  engine.onTrace = onTrace;
  engine.onClose = () => {
    element("connection").textContent = "disconnected: reload the page once the engine runs";
    show("the connection to the engine closed", true);
  };
  await refreshInstruments();
  await discover();
}

element("discover").onclick = () => void attempt(discover);
element("source-on").onclick = () => void attempt(() => configureSource(true));
element("source-off").onclick = () => void attempt(() => configureSource(false));
element("take").onclick = () => void attempt(async () => {
    await (engine as Engine).call("control.take", { id: selected?.id });
  });
element("release").onclick = () => void attempt(async () => {
    await (engine as Engine).call("control.release", { id: selected?.id });
  });
element("close").onclick = () => void attempt(async () => {
    await (engine as Engine).call("instrument.close", { id: selected?.id });
  });
element("add-measurement").onclick = () => void attempt(addMeasurement);
element("add-limit").onclick = () => void attempt(addLimit);
element("store-reference").onclick = () => void attempt(storeReference);
element("reference-shown").onchange = () => void attempt(applyMath);
element("difference").onchange = () => void attempt(applyMath);
element("math-offset").onchange = () => void attempt(applyMath);
element("add-peak").onclick = () => void attempt(() => addMarkerOf("peak"));
element("add-next-peak").onclick = () => void attempt(() => addMarkerOf("next_peak"));
canvas.onclick = (event) => {
  const x = event.clientX - canvas.getBoundingClientRect().left;
  const y = event.clientY - canvas.getBoundingClientRect().top;
  if (latest !== undefined && isInPlot(x, y, canvas.clientWidth, canvas.clientHeight)) {
    const { startHz, stopHz } = axisRange(latest.header);
    const frequency = frequencyAtX(x, canvas.clientWidth, startHz, stopHz);
    void attempt(() => addMarkerOf(element<HTMLSelectElement>("click-type").value as MarkerType, frequency));
  }
};
element("peak-table").onclick = (event) => {
  const row = (event.target as HTMLElement).closest<HTMLElement>("tr.peak");
  if (row?.dataset.frequency !== undefined) {
    void attempt(() => addMarkerOf("normal", Number(row.dataset.frequency)));
  }
};
for (const input of settingInputs) {
  input.onchange = () => void attempt(() => configure(input));
}
for (const id of ["reference", "scale"]) {
  element(id).oninput = () => (changed = true);
}
new ResizeObserver(() => (changed = true)).observe(canvas);
requestAnimationFrame(draw);
void attempt(async () => {
  try {
    await start();
  } catch (error) {
    element("connection").textContent = "not connected";
    throw error;
  }
});
