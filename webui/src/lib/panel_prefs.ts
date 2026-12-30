import { browserStorage } from "./storage";

export interface PanelPrefs {
  open: boolean;
  width: number;
  folds: Record<string, boolean>; // device address → folded, for the cards the user folded or unfolded
}

export const panel_key = "rfb:panel";

/** CSS pixels; `plots` is the room it leaves them. */
export const panel_width = { min: 256, max: 640, initial: 320, plots: 220 };

/** A missing or broken entry gives the defaults. */
export function loadPanelPrefs(storage: Pick<Storage, "getItem"> = browserStorage("localStorage")): PanelPrefs {
  let raw: Partial<PanelPrefs> = {};
  try {
    raw = (JSON.parse(storage.getItem(panel_key) ?? "{}") ?? {}) as Partial<PanelPrefs>;
  } catch {
  }
  const width = typeof raw.width === "number" && Number.isFinite(raw.width) ? raw.width : panel_width.initial;
  return {
    open: raw.open !== false,
    width: Math.min(panel_width.max, Math.max(panel_width.min, width)),
    folds: Object.fromEntries(Object.entries(typeof raw.folds === "object" && raw.folds !== null ? raw.folds : {}).filter(([, folded]) => typeof folded === "boolean")),
  };
}
export function savePanelPrefs(prefs: PanelPrefs, storage: Pick<Storage, "setItem"> = browserStorage("localStorage")): void {
  try {
    storage.setItem(panel_key, JSON.stringify(prefs));
  } catch {
    // quota or privacy mode: the page keeps what is in memory
  }
}

export const more_key = "rfb:more";

export function loadMore(storage: Pick<Storage, "getItem"> = browserStorage("localStorage")): string[] {
  try {
    const raw = JSON.parse(storage.getItem(more_key) ?? "[]") as unknown;
    return Array.isArray(raw) ? raw.filter((id): id is string => typeof id === "string") : [];
  } catch {
    return [];
  }
}

export function saveMore(id: string, open: boolean, storage: Pick<Storage, "getItem" | "setItem"> = browserStorage("localStorage")): void {
  const rest = loadMore(storage).filter((held) => held !== id);
  try {
    storage.setItem(more_key, JSON.stringify(open ? [...rest, id] : rest));
  } catch {
    // quota or privacy mode
  }
}
