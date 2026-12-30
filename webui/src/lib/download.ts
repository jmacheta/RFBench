import { decodeFrame, type DecodedFrame } from "./protocol";

export function downloadBlob(blob: Blob, name: string): void {
  const url = URL.createObjectURL(blob);
  const anchor = document.createElement("a");
  anchor.href = url;
  anchor.download = name;
  anchor.click();
  // Firefox and Safari read the blob after the click returns.
  setTimeout(() => URL.revokeObjectURL(url), 0);
}

export function decodeBytes(base64: string): Uint8Array {
  const text = atob(base64);
  const bytes = new Uint8Array(text.length);
  for (let index = 0; index < text.length; ++index) {
    bytes[index] = text.charCodeAt(index);
  }
  return bytes;
}

export function decodeFile(base64: string): DecodedFrame {
  return decodeFrame(decodeBytes(base64).buffer as ArrayBuffer);
}

export async function encodeFile(file: File): Promise<string> {
  const bytes = new Uint8Array(await file.arrayBuffer());
  let text = "";
  for (const byte of bytes) {
    text += String.fromCharCode(byte);
  }
  return btoa(text);
}

export const base64Blob = (base64: string, type = ""): Blob => new Blob([decodeBytes(base64).buffer as ArrayBuffer], { type });
