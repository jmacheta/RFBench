import type { Direction, Tile } from "./lib/layout";

/** What the workspace lets a tile do and show; the tree hands it down to every tile. */
export interface TileOps {
  index: number;
  focused: boolean;
  maximized: boolean;
  canClose: boolean;
  /** The session id of the tile's device in this server run; null when the device is not open. */
  sessionId: string | null;
  devices: { id: string; address: string; name: string }[];
  onFocus: () => void;
  onPatch: (patch: Partial<Omit<Tile, "t" | "id">>) => void;
  onSplit: (dir: Direction) => void;
  onMaximize: () => void;
  onClose: () => void;
  onDevices: () => void;
  /** Opens the device the tile names (`device.open`); rejects with the server's error. */
  onOpen: () => Promise<void>;
}
