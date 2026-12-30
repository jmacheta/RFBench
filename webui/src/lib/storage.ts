const none = { getItem: () => null, setItem: () => undefined, removeItem: () => undefined } as unknown as Storage;

/** A blocked storage throws at the access itself; the page then keeps nothing. */
export function browserStorage(kind: "localStorage" | "sessionStorage"): Storage {
  try {
    return window[kind];
  } catch {
    return none;
  }
}
