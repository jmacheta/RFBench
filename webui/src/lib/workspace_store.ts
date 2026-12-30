// The tabs last as long as the browser tab and the server run; the saved default layouts stay in localStorage.

import { browserStorage } from "./storage";
import type { OpenDevice } from "./devices";
import { emptyWorkspace, parseWorkspace, serialiseWorkspace, tabTitle, type Workspace } from "./layout";
import { deviceColor } from "./rail";

export const workspace_key = "rfb:workspace";
export const measure_prefix = "rfb:measure:";
export const plan_prefix = "rfb:plan:";
const run_key = "rfb:run";

export function startRun(run: string, storage: Storage = browserStorage("sessionStorage")): void {
  if (storage.getItem(run_key) === run) {
    return;
  }
  for (const key of Object.keys(storage)) {
    if (key === workspace_key || key.startsWith(measure_prefix) || key.startsWith(plan_prefix)) {
      storage.removeItem(key);
    }
  }
  storage.setItem(run_key, run);
}

type Read = Pick<Storage, "getItem">;
type Write = Pick<Storage, "setItem">;

function read(storage: Read): Workspace | null {
  const text = storage.getItem(workspace_key);
  return text === null ? null : parseWorkspace(text);
}

export function loadWorkspace(session: Read = browserStorage("sessionStorage"), local: Read = browserStorage("localStorage")): Workspace {
  storePending();
  return read(session) ?? { ...emptyWorkspace(), defaults: read(local)?.defaults ?? {} };
}

let pending: { ws: Workspace; timer: ReturnType<typeof setTimeout> } | null = null;

/** A drag changes the workspace on each move: stored once per 200 ms, and by `storePending`. */
export function saveWorkspaceSoon(ws: Workspace): void {
  pending = { ws, timer: pending?.timer ?? setTimeout(storePending, 200) };
}

export function storePending(): void {
  if (pending !== null) {
    saveWorkspace(pending.ws);
  }
}

export function saveWorkspace(ws: Workspace, session: Write = browserStorage("sessionStorage"), local: Write = browserStorage("localStorage")): void {
  clearTimeout(pending?.timer);
  pending = null;
  try {
    session.setItem(workspace_key, serialiseWorkspace(ws));
    local.setItem(workspace_key, serialiseWorkspace({ ...ws, tabs: [], active: 0 }));
  } catch {
    // quota or privacy mode
  }
}

const names_key = "rfb:names";

/** By address, the first seen first: a closed device keeps its name and colour. */
const seenNames: Record<string, string> = storedNames();

function storedNames(): Record<string, string> {
  try {
    return (JSON.parse(browserStorage("localStorage").getItem(names_key) ?? "{}") ?? {}) as Record<string, string>;
  } catch {
    return {}; // a damaged entry only loses the names
  }
}

/** Read where it is shown: the list does not tell when it changes. */
export const nameOf = (address: string): string | undefined => seenNames[address];
export const knownAddresses = (): string[] => Object.keys(seenNames);

export function rememberNames(devices: OpenDevice[]): void {
  for (const device of devices) {
    seenNames[device.address] = device.name;
  }
  try {
    browserStorage("localStorage").setItem(names_key, JSON.stringify(seenNames));
  } catch {
    // quota or privacy mode: the names last as long as the page
  }
}

export const colorOf = (address: string, devices: OpenDevice[]): string => deviceColor(Object.keys(seenNames), address, devices.map((device) => device.address));

export const tabTitles = (ws: Workspace, devices: OpenDevice[] = []): string[] =>
  ws.tabs.map((tab) => tabTitle(tab.root, (address) => devices.find((device) => device.address === address)?.name ?? seenNames[address] ?? address));
