// null while the page draws itself
let picture_ratio: number | null = null;
let left_out: ReadonlySet<string> = new Set();

export const drawingPicture = (): boolean => picture_ratio !== null;

/** The display's, or the picture's while one is drawn. */
export const pixelRatio = (): number => picture_ratio ?? (window.devicePixelRatio || 1);

/** uPlot knows only the display's ratio. */
export const pictureScale = (): number => pixelRatio() / (window.devicePixelRatio || 1);

/** In its own colours and pixel ratio; `draw` must not wait for anything, so the page never shows in them. */
export function inPicture<T>(ratio: number, colors: "light" | "dark", draw: () => T): T {
  const root = document.documentElement;
  const scheme = root.dataset.scheme;
  picture_ratio = ratio;
  root.dataset.scheme = colors;
  try {
    return draw();
  } finally {
    picture_ratio = null;
    root.dataset.scheme = scheme;
  }
}

/** `names` holds keys of traces and ids of markers. */
export function leavingOut<T>(names: ReadonlySet<string>, draw: () => T): T {
  left_out = names;
  try {
    return draw();
  } finally {
    left_out = new Set();
  }
}

export const isLeftOut = (name: string): boolean => left_out.has(name);
