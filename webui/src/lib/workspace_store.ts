/**
 * The workspace and the rail's collapsed state in localStorage (doc/webui.md#workspace): one key holds the JSON form of
 * `layout.ts`, another the rail state. A missing, unreadable or newer-versioned entry gives an empty workspace, so a
 * broken entry never stops the page.
 */

import { emptyWorkspace, parseWorkspace, serialiseWorkspace, type Workspace } from "./layout";

/** The localStorage key. */
export const workspace_key = "rfb:workspace";

/** The key of the rail's collapsed state; its own key, so the layout version does not move with it. */
export const rail_key = "rfb:rail";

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

/**
 * Loads whether the device rail is collapsed.
 *
 * @param storage the storage to read; the page's by default
 *
 * @return true when the stored state is "collapsed"
 */
export function loadRailCollapsed(storage: Pick<Storage, "getItem"> = window.localStorage): boolean {
  return storage.getItem(rail_key) === "collapsed";
}

/**
 * Stores whether the device rail is collapsed; a full or blocked storage is ignored.
 *
 * @param collapsed true to collapse the rail
 * @param storage the storage to write; the page's by default
 */
export function saveRailCollapsed(collapsed: boolean, storage: Pick<Storage, "setItem"> = window.localStorage): void {
  try {
    storage.setItem(rail_key, collapsed ? "collapsed" : "open");
  } catch {
    // quota or privacy mode: nothing to do
  }
}
