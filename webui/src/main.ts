import App from "./App.svelte";
import { mount } from "svelte";
import { plot_font } from "./lib/plot";
import { numberFields } from "./number_field";
import "./styles.css";

const target = document.getElementById("app");
if (target === null) {
  throw new Error("index.html has no #app element");
}

numberFields(document);
// A canvas draws with the fonts that are there: the plots wait for theirs, and go on without them when they do not come.
await Promise.allSettled([400, 600].map((weight) => document.fonts.load(`${weight} 12px ${plot_font}`)));
const app = mount(App, { target });

export default app;