<script lang="ts">
  import Workspace from "./Workspace.svelte";
  import Devices from "./Devices.svelte";
  import { onMount, tick } from "svelte";
  import { errorMessage } from "./lib/format";
  import type { ListedDevice } from "./lib/devices";
  import { freeze } from "./lib/offline";
  import { ProtocolClient, type HelloResult } from "./lib/protocol";
  import { SessionPool } from "./lib/session.svelte";
  import { applyTheme, effectiveScheme, onSystemSchemeChange, storedScheme, storeScheme, type SchemeChoice } from "./lib/theme";

  // One connection for the life of the page; the screens mount only after `hello` answered.
  const client = new ProtocolClient();
  let hello = $state<HelloResult | null>(null);
  let error = $state<string | null>(null);
  // The device sessions of the page, created with the connection.
  let pool = $state<SessionPool | null>(null);
  let route = $state(window.location.hash);
  // The connection ended under a running page: the screen keeps the last data and takes no input.
  let lost = $state(false);
  // The server answers again, but without the device on screen: only the user gives up the last data.
  let restarted = $state(false);
  let screen = $state<HTMLElement | null>(null);
  // The colour scheme of the page; the theme module keeps it on <html>.
  let schemeChoice = $state<SchemeChoice>("auto");
  let scheme = $state<"light" | "dark">("light");

  onMount(() => {
    client.on("connection.lost", () => {
      lost = true;
      // A modal dialog would keep the banner out of reach.
      document.querySelectorAll<HTMLDialogElement>("dialog[open]").forEach((dialog) => dialog.close());
      // After the screen has drawn the loss, so that what it removes or adds is not missed.
      void tick().then(() => screen !== null && freeze(screen));
      void reconnect();
    });
    schemeChoice = storedScheme();
    scheme = effectiveScheme(schemeChoice);
    client
      .connect()
      .then((result) => {
        pool = new SessionPool(client);
        hello = result;
      })
      .catch((reason: unknown) => {
        error = errorMessage(reason);
      });
    // A lost page keeps its screen: another one would come up empty.
    const onHashChange = () => {
      if (!lost) {
        route = window.location.hash;
      }
    };
    window.addEventListener("hashchange", onHashChange);
    // The system preference changes under "auto": the state follows it, so the switch label and the plots update too.
    const offSystem = onSystemSchemeChange(() => {
      scheme = effectiveScheme(schemeChoice);
      applyTheme(schemeChoice);
    });
    return () => {
      window.removeEventListener("hashchange", onHashChange);
      offSystem();
    };
  });

  // The hash `#/device/<id>` is the whole router; the {#key} on the screen makes a hash change from one device to
  // another recreate it, so its watch follows the new id.
  const deviceId = $derived(
    route.startsWith("#/device/") ? decodeURIComponent(route.slice("#/device/".length)) : null,
  );

  /**
   * Sets the colour scheme from the settings menu: the choice is kept in localStorage.
   *
   * @param choice the scheme the user picked
   */
  function setScheme(choice: SchemeChoice): void {
    schemeChoice = choice;
    scheme = effectiveScheme(choice);
    applyTheme(choice);
    storeScheme(choice);
  }
  const retry_ms = 2000;

  /** Waits for the server; the page starts over by itself where that loses nothing: its device is still open. */
  async function reconnect(): Promise<void> {
    for (;;) {
      await new Promise((resolve) => setTimeout(resolve, retry_ms));
      const probe = new ProtocolClient();
      try {
        await probe.connect();
        const { devices } = await probe.request<{ devices: ListedDevice[] }>("devices.list");
        if (deviceId === null || devices.some((entry) => entry.device === deviceId || entry.address === deviceId)) {
          window.location.reload();
        } else {
          restarted = true;
        }
        return;
      } catch {
        // not there yet
      } finally {
        probe.close();
      }
    }
  }

  /** Alt+M would remount the tiles of a lost page, and their data would be gone. */
  function onKeydown(event: KeyboardEvent): void {
    if (lost && event.altKey && event.key.toLowerCase() === "m") {
      event.stopImmediatePropagation();
    }
  }
</script>

<svelte:window onkeydowncapture={onKeydown} />

{#if lost}
  <div class="lost" role="alert">
    <span>{restarted ? "The server was restarted and its devices are closed. The screen shows the last received data." : "Connection to the server lost. The screen shows the last received data. Reconnecting…"}</span>
    <button onclick={() => window.location.reload()}>Reconnect</button>
  </div>
{/if}

<main class="app-main" bind:this={screen}>
  {#if error !== null}
    <p role="alert">Could not connect to the server: {error}</p>
  {:else if hello === null}
    <p>Connecting to the server…</p>
  {:else if deviceId !== null && pool !== null}
    {#key deviceId}
      <Workspace {client} {pool} {deviceId} {scheme} {schemeChoice} onScheme={setScheme} />
    {/key}
  {:else}
    <Devices {client} {pool} {schemeChoice} onScheme={setScheme} />
  {/if}
</main>

<style>
  /* The screen fills the page: the device view fits one screen with no page scroll;
     the device list scrolls inside when it is longer than the screen. */
  .app-main {
    flex: 1;
    min-height: 0;
    display: flex;
    flex-direction: column;
    overflow: auto;
  }
  .app-main :global([inert]) {
    filter: grayscale(1);
  }
  .lost {
    display: flex;
    gap: 1rem;
    align-items: center;
    justify-content: center;
    padding: var(--pad);
    background: #b3261e;
    color: #fff;
    font-weight: 600;
  }
  .lost button {
    border-color: #fff;
    background: none;
    color: inherit;
  }
  .lost button:hover {
    background: rgb(255 255 255 / 0.15);
  }
</style>