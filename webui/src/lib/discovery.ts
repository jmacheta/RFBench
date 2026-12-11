/**
 * Repeated discovery of the device list (doc/plan.md#p5n): one `devices.discover` at a time, the next one a fixed
 * interval after the previous ended, and none once the list page is left.
 */

/**
 * The interval between two discoveries, in milliseconds: 25 times the measured `devices.discover` of the slowest plugin
 * on the bench, so a page never asks while the server is still answering (doc/webui.md#screens).
 */
export const discover_interval_ms = 2000;

/**
 * Runs `discover` while the device list is shown: the first call at once, every next one `discover_interval_ms` after
 * the previous one ended, never two at the same time, and none after {@link stop}.
 *
 * @param discover the call that lists the devices; it rejects when the server refuses it
 * @param onRound receives every call that ended well
 * @param onError receives every failed call; the list keeps what it has
 */
export function scheduleDiscovery(
  discover: () => Promise<void>,
  onRound: () => void,
  onError: (error: unknown) => void,
): () => void {
  let timer: ReturnType<typeof setTimeout> | null = null;
  let stopped = false;

  // Each call schedules the next one only once it has ended, so two never run at the same time.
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