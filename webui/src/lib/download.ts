export function downloadBlob(blob: Blob, name: string): void {
  const url = URL.createObjectURL(blob);
  const anchor = document.createElement("a");
  anchor.href = url;
  anchor.download = name;
  anchor.click();
  // Firefox and Safari read the blob after the click returns.
  setTimeout(() => URL.revokeObjectURL(url), 0);
}