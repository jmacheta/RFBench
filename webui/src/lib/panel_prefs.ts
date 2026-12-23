/** How the user keeps the device panel: pinned or over the plots, its width and the folded cards; in localStorage. */

export interface PanelPrefs {
  pinned: boolean;
  width: number;
  collapsed: string[]; // device addresses
}

/** The localStorage key. */
export const panel_key = "rfb:panel";

/** The panel's widths in CSS pixels, and the room it leaves the plots. */
export const panel_width = { min: 256, max: 640, initial: 304, plots: 220 };

/** The stored preferences; a missing or broken entry gives the defaults. */
export function loadPanelPrefs(storage: Pick<Storage, "getItem"> = window.localStorage): PanelPrefs {
  let raw: Partial<PanelPrefs> = {};
  try {
    raw = (JSON.parse(storage.getItem(panel_key) ?? "{}") ?? {}) as Partial<PanelPrefs>;
  } catch {
    // the defaults
  }
  const width = typeof raw.width === "number" && Number.isFinite(raw.width) ? raw.width : panel_width.initial;
  return {
    pinned: raw.pinned === true,
    width: Math.min(panel_width.max, Math.max(panel_width.min, width)),
    collapsed: Array.isArray(raw.collapsed) ? raw.collapsed.filter((entry) => typeof entry === "string") : [],
  };
}

/** Stores the preferences; a full or blocked storage is ignored. */
export function savePanelPrefs(prefs: PanelPrefs, storage: Pick<Storage, "setItem"> = window.localStorage): void {
  try {
    storage.setItem(panel_key, JSON.stringify(prefs));
  } catch {
    // quota or privacy mode: the page keeps what is in memory
  }
}
