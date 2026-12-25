// The tabs last as long as the browser tab and the server run; the saved default layouts stay in localStorage.

import type { OpenDevice } from "./devices";
import { emptyWorkspace, parseWorkspace, serialiseWorkspace, tabTitle, type Workspace } from "./layout";
import { deviceColor } from "./rail";

export const workspace_key = "rfb:workspace";
export const measure_prefix = "rfb:measure:";
const run_key = "rfb:run";

/** Drops the tabs and measurement settings of an earlier server run. */
export function startRun(run: string, storage: Storage = window.sessionStorage): void {
  if (storage.getItem(run_key) === run) {
    return;
  }
  for (const key of Object.keys(storage)) {
    if (key === workspace_key || key.startsWith(measure_prefix)) {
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

export function loadWorkspace(session: Read = window.sessionStorage, local: Read = window.localStorage): Workspace {
  return read(session) ?? { ...emptyWorkspace(), defaults: read(local)?.defaults ?? {} };
}

export function saveWorkspace(ws: Workspace, session: Write = window.sessionStorage, local: Write = window.localStorage): void {
  try {
    session.setItem(workspace_key, serialiseWorkspace(ws));
    local.setItem(workspace_key, serialiseWorkspace({ ...ws, tabs: [], active: 0 }));
  } catch {
    // quota or privacy mode
  }
}

const names_key = "rfbench.names";

/** The names of the devices seen open, by address, the first seen first: a closed device keeps its name and colour. */
export const seenNames: Record<string, string> = storedNames();

function storedNames(): Record<string, string> {
  try {
    return (JSON.parse(localStorage.getItem(names_key) ?? "{}") ?? {}) as Record<string, string>;
  } catch {
    return {}; // a damaged entry only loses the names
  }
}

/** Keeps the names of the open devices. */
export function rememberNames(devices: OpenDevice[]): void {
  for (const device of devices) {
    seenNames[device.address] = device.name;
  }
  try {
    localStorage.setItem(names_key, JSON.stringify(seenNames));
  } catch {
    // quota or privacy mode: the names last as long as the page
  }
}

/** The colour of a device on every screen. */
export const colorOf = (address: string, devices: OpenDevice[]): string => deviceColor(Object.keys(seenNames), address, devices.map((device) => device.address));

/** The titles of a workspace's tabs: a tab's name, or the names of its devices. */
export const tabTitles = (ws: Workspace, devices: OpenDevice[] = []): string[] =>
  ws.tabs.map((tab) => tabTitle(tab, (address) => devices.find((device) => device.address === address)?.name ?? seenNames[address] ?? address));
