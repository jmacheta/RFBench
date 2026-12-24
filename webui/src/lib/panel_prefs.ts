/** How the user keeps the device panel: shown or as a strip, its width and which cards are folded; in localStorage. */

export interface PanelPrefs {
  open: boolean;
  width: number;
  folds: Record<string, boolean>; // device address → folded, for the cards the user folded or unfolded himself
}

/** The localStorage key. */
export const panel_key = "rfb:panel";

/** The panel's widths in CSS pixels, and the room it leaves the plots. */
export const panel_width = { min: 256, max: 640, initial: 320, plots: 220 };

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
    open: raw.open !== false,
    width: Math.min(panel_width.max, Math.max(panel_width.min, width)),
    folds: Object.fromEntries(Object.entries(typeof raw.folds === "object" && raw.folds !== null ? raw.folds : {}).filter(([, folded]) => typeof folded === "boolean")),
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

/** The localStorage key of the sections whose "More" the user opened. */
export const more_key = "rfb:more";

/** The section ids whose "More" is open; a missing or broken entry is none. */
export function loadMore(storage: Pick<Storage, "getItem"> = window.localStorage): string[] {
  try {
    const raw = JSON.parse(storage.getItem(more_key) ?? "[]") as unknown;
    return Array.isArray(raw) ? raw.filter((id): id is string => typeof id === "string") : [];
  } catch {
    return [];
  }
}

/** Keeps whether one section's "More" is open; a full or blocked storage is ignored. */
export function saveMore(id: string, open: boolean, storage: Pick<Storage, "getItem" | "setItem"> = window.localStorage): void {
  const rest = loadMore(storage).filter((held) => held !== id);
  try {
    storage.setItem(more_key, JSON.stringify(open ? [...rest, id] : rest));
  } catch {
    // quota or privacy mode
  }
}
