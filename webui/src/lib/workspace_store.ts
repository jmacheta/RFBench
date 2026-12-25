/**
 * What the page keeps in localStorage: the workspace and the names of the devices it saw. The workspace: one key holds the JSON form of `layout.ts`. A missing, unreadable or newer-versioned
 * entry gives an empty workspace, so a broken entry never stops the page.
 */

import type { OpenDevice } from "./devices";
import { emptyWorkspace, parseWorkspace, serialiseWorkspace, tabTitle, type Workspace } from "./layout";
import { deviceColor } from "./rail";

/** The localStorage key. */
export const workspace_key = "rfb:workspace";

/**
 * Loads the stored workspace.
 *
 * @param storage the storage to read; the page's by default
 *
 * @return the workspace; empty when nothing usable is stored
 */
export function loadWorkspace(storage: Pick<Storage, "getItem"> = window.localStorage): Workspace {
  const text = storage.getItem(workspace_key);
  return (text === null ? null : parseWorkspace(text)) ?? emptyWorkspace();
}

/**
 * Stores the workspace; a full or blocked storage is ignored, the page keeps working with what is in memory.
 *
 * @param ws the workspace
 * @param storage the storage to write; the page's by default
 */
export function saveWorkspace(ws: Workspace, storage: Pick<Storage, "setItem"> = window.localStorage): void {
  try {
    storage.setItem(workspace_key, serialiseWorkspace(ws));
  } catch {
    // quota or privacy mode: nothing to do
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
export const colorOf = (address: string): string => deviceColor(Object.keys(seenNames), address);

/** The titles of a workspace's tabs: a tab's name, or the names of its devices. */
export const tabTitles = (ws: Workspace, devices: OpenDevice[] = []): string[] =>
  ws.tabs.map((tab) => tabTitle(tab, (address) => devices.find((device) => device.address === address)?.name ?? seenNames[address] ?? address));
