<script lang="ts">
  import Workspace from "./Workspace.svelte";
  import Devices from "./Devices.svelte";
  import { onMount } from "svelte";
  import { errorMessage } from "./lib/format";
  import { ProtocolClient, type HelloResult } from "./lib/protocol";
  import { SessionPool } from "./lib/session.svelte";
  import { applyTheme, effectiveScheme, onSystemSchemeChange, storedScheme, storeScheme, type SchemeChoice } from "./lib/theme";
  import "./styles.css";

  // One connection for the life of the page; the screens mount only after `hello` answered (doc/protocol.md).
  const client = new ProtocolClient();
  let hello = $state<HelloResult | null>(null);
  let error = $state<string | null>(null);
  // The device sessions of the page, created with the connection.
  let pool = $state<SessionPool | null>(null);
  let route = $state(window.location.hash);
  // The colour scheme of the page (doc/plan.md#p5l); the theme module keeps it on <html>.
  let schemeChoice = $state<SchemeChoice>("auto");
  let scheme = $state<"light" | "dark">("light");

  onMount(() => {
    schemeChoice = storedScheme();
    scheme = effectiveScheme(schemeChoice);
    client
      .connect()
      .then((result) => {
        pool = new SessionPool(client, result.client);
        hello = result;
      })
      .catch((reason: unknown) => {
        error = errorMessage(reason);
      });
    const onHashChange = () => {
      route = window.location.hash;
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

  // The hash `#/device/<id>` is the whole router (doc/webui.md#screens); the {#key} on the screen makes a hash
  // change from one device to another recreate it, so its watch follows the new id.
  const deviceId = $derived(
    route.startsWith("#/device/") ? decodeURIComponent(route.slice("#/device/".length)) : null,
  );

  /**
   * Cycles the colour scheme: the system preference, light, dark; the choice is kept in localStorage.
   */
  function cycleScheme(): void {
    schemeChoice = schemeChoice === "auto" ? "light" : schemeChoice === "light" ? "dark" : "auto";
    scheme = effectiveScheme(schemeChoice);
    applyTheme(schemeChoice);
    storeScheme(schemeChoice);
  }
</script>

<header class="app-header">
  <h1>RFBench</h1>
  <button class="scheme-switch" onclick={cycleScheme} aria-label={`Colour scheme: ${schemeChoice}`}>
    {schemeChoice === "auto" ? `Scheme: ${scheme} (auto)` : `Scheme: ${schemeChoice}`}
  </button>
</header>
<main class="app-main">
  {#if error !== null}
    <p role="alert">Could not connect to the server: {error}</p>
  {:else if hello === null}
    <p>Connecting to the server…</p>
  {:else if deviceId !== null && pool !== null}
    {#key deviceId}
      <Workspace {client} {pool} {deviceId} {scheme} />
    {/key}
  {:else}
    <Devices {client} />
  {/if}
</main>

<style>
  .app-header {
    display: flex;
    align-items: baseline;
    gap: var(--gap);
    flex-wrap: wrap;
    flex: none;
  }
  .app-header h1 {
    margin-right: auto;
  }
  .scheme-switch {
    font-size: 0.8em;
    padding: 0.15rem 0.55rem;
  }
  /* The screen fills the rest of the page: the device view fits one screen with no page scroll (doc/plan.md#p5l);
     the device list scrolls inside when it is longer than the screen. */
  .app-main {
    flex: 1;
    min-height: 0;
    display: flex;
    flex-direction: column;
    overflow: auto;
  }
</style>