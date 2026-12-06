# GUI

The web GUI: a TypeScript application without a framework, bundled by esbuild into static files that the engine serves
([interfaces](../doc/functional/interfaces.md#gui)). It is a client of the engine's [API](../doc/functional/api.md) and
nothing else.

CMake builds it into `<datadir>/rfbench/gui` of the build tree when it finds npm; for a change to the GUI,
`cmake --build --preset native-linux-debug` and a reload of the page are enough. `npm run check` type-checks and
`npm test` runs the unit tests, here in `gui/`.

| File | Contents |
| --- | --- |
| `index.html`, `style.css`, `favicon.svg` | the page, copied as they are |
| `src/api.ts` | the WebSocket client: JSON-RPC calls, notifications, the binary trace frame decoder |
| `src/plot.ts` | axis labels, number input and the spectrum plot |
| `src/settings.ts` | what a device setting's descriptor allows, how its value is written and typed text becomes a value |
| `src/main.ts` | the page's logic: instruments, control, settings with their applied values, the device settings built from their descriptors, the live trace |
| `test/` | unit tests for Node.js's test runner |

The plot draws on a 2D canvas: a trace of 1001 points takes about 1 ms in software-rendered headless Chromium, so 30
traces per second leave the browser idle. A trace of 10 001 points takes 7 ms, too much for several views at 30 traces
per second, so WebGL comes with the views that need it: long traces, persistence and spectrograms.
