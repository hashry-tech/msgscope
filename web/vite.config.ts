import adapter from '@sveltejs/adapter-static';
import { sveltekit } from '@sveltejs/kit/vite';
import { defineConfig } from 'vite';

export default defineConfig({
	plugins: [
		sveltekit({
			compilerOptions: {
				// Force runes mode for the project, except for libraries. Can be removed in svelte 6.
				runes: ({ filename }) =>
					filename.split(/[/\\]/).includes('node_modules') ? undefined : true
			},

			// The page is built to plain files in web/build. The Go server packs them into its
			// binary and serves them. There is no server-side code here: every path that is not
			// a file gets index.html, and the page then asks the Go server for its data.
			adapter: adapter({ fallback: 'index.html' })
		})
	],
	server: {
		// `npm run dev`: pass the API on to a msgscope-server running beside it.
		proxy: {
			'/api': 'http://localhost:8080',
			'/ingest': 'http://localhost:8080'
		}
	}
});
