import { browserStorage } from "./storage";

export type SchemeChoice = "auto" | "light" | "dark";

const scheme_key = "rfb:scheme";

const dark_query = window.matchMedia("(prefers-color-scheme: dark)");

/** `?scheme=` goes before the stored choice and is not stored itself. */
export function storedScheme(): SchemeChoice {
  const from_url = new URLSearchParams(window.location.search).get("scheme");
  if (from_url === "light" || from_url === "dark" || from_url === "auto") {
    return from_url;
  }
  const stored = browserStorage("localStorage").getItem(scheme_key);
  return stored === "light" || stored === "dark" ? stored : "auto";
}

export function effectiveScheme(choice: SchemeChoice): "light" | "dark" {
  return choice === "auto" ? (dark_query.matches ? "dark" : "light") : choice;
}

export function applyTheme(choice: SchemeChoice): void {
  document.documentElement.dataset.scheme = effectiveScheme(choice);
}

export function storeScheme(choice: SchemeChoice): void {
  browserStorage("localStorage").setItem(scheme_key, choice);
}

// At import time, before the first paint, so the page never shows the wrong scheme.
applyTheme(storedScheme());

/** Returns the unsubscribe; the caller checks that its choice is still "auto". */
export function onSystemSchemeChange(onChange: () => void): () => void {
  dark_query.addEventListener("change", onChange);
  return () => dark_query.removeEventListener("change", onChange);
}