/**
 * The web UI's one download: the memory files, the layout file and the tile exports all go through it. DOM code; the
 * e2e downloads cover it.
 */

/**
 * Downloads a blob under a name: an anchor click; the browser keeps no copy of the file.
 *
 * @param blob the file's bytes
 * @param name the file name
 */
export function downloadBlob(blob: Blob, name: string): void {
  const url = URL.createObjectURL(blob);
  const anchor = document.createElement("a");
  anchor.href = url;
  anchor.download = name;
  anchor.click();
  // The URL lives until the next task: Firefox and Safari read the blob after the click returns, and a revoke that
  // runs synchronously with the click can drop the download in those browsers.
  setTimeout(() => URL.revokeObjectURL(url), 0);
}