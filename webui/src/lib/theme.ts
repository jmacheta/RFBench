/**
 * The colour scheme of the UI (doc/plan.md#p5l): the choice kept in the browser's memory, else the system
 * preference. It lives as the `data-scheme` attribute of <html>, which the CSS of src/styles.css reads. Pure of
 * Svelte; the caller re-renders on change.
 */

/** The colour schemes: the system preference, or a choice kept in localStorage. */
export type SchemeChoice = "auto" | "light" | "dark";

const scheme_key = "rfb:scheme";

/** The media query of the system's dark preference. */
const dark_query = window.matchMedia("(prefers-color-scheme: dark)");

/**
 * The scheme choice: the `?scheme=` parameter when it names a scheme, else the stored choice, else "auto". A
 * parameter that does not name a scheme is ignored; the parameter is not stored.
 *
 * @return the scheme choice
 */
export function storedScheme(): SchemeChoice {
  const from_url = new URLSearchParams(window.location.search).get("scheme");
  if (from_url === "light" || from_url === "dark" || from_url === "auto") {
    return from_url;
  }
  const stored = window.localStorage.getItem(scheme_key);
  return stored === "light" || stored === "dark" ? stored : "auto";
}

/**
 * The scheme in force: the choice, else the system's preference.
 *
 * @param choice the scheme choice
 *
 * @return the scheme the CSS applies
 */
export function effectiveScheme(choice: SchemeChoice): "light" | "dark" {
  return choice === "auto" ? (dark_query.matches ? "dark" : "light") : choice;
}

/**
 * Applies the scheme to the document as a data attribute, so the CSS of src/styles.css follows it; it stores
 * nothing, so a scheme that came from the `?scheme=` parameter is not kept as the choice.
 *
 * @param choice the scheme choice to apply
 */
export function applyTheme(choice: SchemeChoice): void {
  document.documentElement.dataset.scheme = effectiveScheme(choice);
}

/**
 * Stores the scheme choice the user picked, so the next load keeps it.
 *
 * @param choice the scheme choice to store
 */
export function storeScheme(choice: SchemeChoice): void {
  window.localStorage.setItem(scheme_key, choice);
}

// The attribute goes on <html> at import time, before the first paint, so the page never shows the wrong scheme.
applyTheme(storedScheme());

/**
 * Subscribes to changes of the system's dark preference and returns the unsubscribe; the caller re-checks its
 * choice, so the page follows the system only while the choice is "auto".
 *
 * @param onChange called when the system preference changes
 *
 * @return the unsubscribe function
 */
export function onSystemSchemeChange(onChange: () => void): () => void {
  dark_query.addEventListener("change", onChange);
  return () => dark_query.removeEventListener("change", onChange);
}