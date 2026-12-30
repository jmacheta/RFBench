<script lang="ts">
  import Workspace from "./Workspace.svelte";
  import Devices from "./Devices.svelte";
  import { onMount, tick } from "svelte";
  import { errorMessage } from "./lib/format";
  import type { ListedDevice } from "./lib/devices";
  import { freeze } from "./lib/offline";
  import { ProtocolClient, type HelloResult } from "./lib/protocol";
  import { SessionPool } from "./lib/session.svelte";
  import { deviceOf } from "./lib/name";
  import { startRun } from "./lib/workspace_store";
  import { applyTheme, effectiveScheme, onSystemSchemeChange, storedScheme, storeScheme, type SchemeChoice } from "./lib/theme";

  const client = new ProtocolClient();
  let hello = $state<HelloResult | null>(null);
  let error = $state<string | null>(null);
  let pool = $state<SessionPool | null>(null);
  let route = $state(window.location.hash);
  let lost = $state(false);
  // The server answers again, but without the device on screen.
  let restarted = $state(false);
  let screen = $state<HTMLElement | null>(null);
  let schemeChoice = $state<SchemeChoice>("auto");
  let scheme = $state<"light" | "dark">("light");

  onMount(() => {
    client.on("connection.lost", () => {
      lost = true;
      // A modal dialog would cover the banner.
      document.querySelectorAll<HTMLDialogElement>("dialog[open]").forEach((dialog) => dialog.close());
      // After the screen has drawn the loss.
      void tick().then(() => screen !== null && freeze(screen));
      void reconnect();
    });
    schemeChoice = storedScheme();
    scheme = effectiveScheme(schemeChoice);
    client
      .connect()
      .then((result) => {
        startRun(result.run);
        pool = new SessionPool(client);
        hello = result;
      })
      .catch((reason: unknown) => {
        error = errorMessage(reason);
        void reconnect();
      });
    // A lost page keeps its screen: another one would come up empty.
    const onHashChange = () => {
      if (!lost) {
        route = window.location.hash;
      }
    };
    window.addEventListener("hashchange", onHashChange);
    const offSystem = onSystemSchemeChange(() => {
      scheme = effectiveScheme(schemeChoice);
      applyTheme(schemeChoice);
    });
    return () => {
      window.removeEventListener("hashchange", onHashChange);
      offSystem();
    };
  });

  const deviceId = $derived(deviceOf(route));

  function setScheme(choice: SchemeChoice): void {
    schemeChoice = choice;
    scheme = effectiveScheme(choice);
    applyTheme(choice);
    storeScheme(choice);
  }
  const retry_ms = 2000;

  /** The page starts over by itself where that loses nothing: its device is still open. */
  async function reconnect(): Promise<void> {
    for (;;) {
      await new Promise((resolve) => setTimeout(resolve, retry_ms));
      const probe = new ProtocolClient();
      try {
        await probe.connect();
        const { devices } = await probe.request<{ devices: ListedDevice[] }>("devices.list");
        // A page that never came up has nothing to keep.
        if (hello === null || deviceId === null || devices.some((entry) => entry.device === deviceId || entry.address === deviceId)) {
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

  /** Alt+M would remount the tiles of a lost page and lose their data. */
  function onKeydown(event: KeyboardEvent): void {
    if (lost && event.altKey && event.key.toLowerCase() === "m") {
      event.stopImmediatePropagation();
    }
  }
</script>

<svelte:window onkeydowncapture={onKeydown} />

{#if lost}
  <div class="lost" role="alert">
    <span>{restarted ? "Server restarted, devices closed." : "Connection lost. Reconnecting…"}</span>
    <button onclick={() => window.location.reload()}>Reconnect</button>
  </div>
{/if}

<main class="app-main" bind:this={screen}>
  {#if error !== null}
    <p role="alert">Could not connect to the server: {error}</p>
  {:else if hello === null}
    <p>Connecting…</p>
  {:else if deviceId !== null && pool !== null}
    {#key deviceId}
      <Workspace {client} {pool} {deviceId} {scheme} {schemeChoice} onScheme={setScheme} />
    {/key}
  {:else}
    <Devices {client} {pool} {schemeChoice} onScheme={setScheme} />
  {/if}
</main>

<style>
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