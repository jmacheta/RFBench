import type { Direction, Tile } from "./lib/layout";
import type { SchemaJson } from "./lib/panel";

/** What the workspace lets a tile do and show; the tree hands it down to every tile. */
export interface TileOps {
  index: number;
  focused: boolean;
  maximized: boolean;
  canClose: boolean;
  /** The session id of the tile's device in this server run; null when the device is not open. */
  sessionId: string | null;
  /** Why the server closed the tile's device, "" when it did not. */
  closedReason: string;
  devices: { id: string; address: string; name: string }[];
  onFocus: () => void;
  onPatch: (patch: Partial<Omit<Tile, "t" | "id">>) => void;
  onSplit: (dir: Direction) => void;
  onMaximize: () => void;
  onClose: () => void;
  onDevices: () => void;
  /** Opens the device the tile names (`device.open`); rejects with the server's error. */
  onOpen: () => Promise<void>;
  /** Tells the workspace what the tile's device offers; true when it laid the tab out anew. */
  onSchema: (schema: SchemaJson) => boolean;
}

/** The export entries a tile offers its view's context menu. */
export interface TileExports {
  items: () => { label: string; reason?: string; run: () => void }[];
}
