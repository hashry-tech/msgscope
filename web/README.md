# The fleet page

The web page of the msgscope fleet viewer. SvelteKit, built to plain files
that the Go server in `../server` packs into its binary.

```sh
npm install        # once
npm run build      # writes build/
npm run check      # type check
npm test           # the page's own logic, with Node's test runner
npm run dev        # with a msgscope-server running on port 8080 beside it
```

After `npm run build`, `make server` in the folder above copies `build/` to
`server/webdist/app` and packs it into `msgscope-server`.

There is no server-side code here. The page gets all its data from the Go
server: `/api/...`. Building needs Node 22.17 or newer: SvelteKit 3 asks for it. `npm test` needs Node
22.6 or newer: it runs a TypeScript file with Node itself, so there is no
test package to install.

## What is where

| File | What it is |
| --- | --- |
| `src/routes/+page.svelte` | The fleet page, `/`: every device, the worst on top |
| `src/routes/device/[name]/+page.svelte` | One device, `/device/NAME` |
| `src/routes/+layout.svelte` | The bar on top of both |
| `src/lib/Tail.svelte` | The live tail panel on the device page |
| `src/lib/api.ts` | The shapes of the server's answers, and how they are fetched |
| `src/lib/format.ts` | How numbers are written and devices ordered. No browser in it |
| `src/app.css` | The one style sheet. Light and dark follow the system |
| `test/format.test.js` | Tests for `format.ts` |

Both pages read their data again every 5 seconds and also listen on
`/api/live`, so a stored batch shows at once.
