/** 25 times the slowest plugin's measured answer. */
export const discover_interval_ms = 2000;

/** The interval runs from the end of the previous call, so two never overlap. */
export function scheduleDiscovery(
  discover: () => Promise<void>,
  onRound: () => void,
  onError: (error: unknown) => void,
): () => void {
  let timer: ReturnType<typeof setTimeout> | null = null;
  let stopped = false;

  const runOnce = async (): Promise<void> => {
    if (stopped) {
      return;
    }
    try {
      await discover();
      if (!stopped) {
        onRound();
      }
    } catch (error) {
      if (!stopped) {
        onError(error);
      }
    }
    if (!stopped) {
      timer = setTimeout(() => void runOnce(), discover_interval_ms);
    }
  };

  void runOnce();

  return () => {
    stopped = true;
    if (timer !== null) {
      clearTimeout(timer);
      timer = null;
    }
  };
}