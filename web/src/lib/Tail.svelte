<script lang="ts">
	// The live tail of one device: every call, as it happens, for a minute at a time.
	//
	// The server cannot call a device. A click here leaves a note on the server, and the
	// device reads it in the answer to its next batch. So the panel first waits, then
	// calls scroll by, and when the time is up the device stops by itself.
	import { tick, untrack } from 'svelte';
	import { askTail } from '#lib/api.ts';
	import type { BatchEvent, CallRow } from '#lib/api.ts';
	import { TAIL_HEAD, count, isFailed, keepLast, tailLine } from '#lib/format.ts';

	const SECONDS = 60; // one click asks for this long
	const KEEP = 500; // lines kept on the page
	const RUN_SCREENS = 3; // new lines run in over at most this many heights of the box
	const RUN_MS = 1500; // a run to the end is over after this long, at the latest

	type Props = {
		name: string;
		/** Seconds of tail the server has left for this device, as of its last answer. */
		tailS: number;
		/** Changes with every answer of the server, so that the same tailS is looked at again. */
		asOf: number;
	};
	let { name, tailS, asOf }: Props = $props();

	let until = $state(0); // when the tail ends, on this browser's clock. 0: none is asked for
	let started = $state(false); // the device's first tail batch has arrived
	let over = $state<'' | 'done' | 'silent'>(''); // how the last tail ended
	let lines = $state<{ text: string; bad: boolean }[]>([]);
	let leftOut = $state(0); // calls the device could not fit into its batches
	let now = $state(Date.now());
	let problem = $state('');
	let asking = $state(false);
	let box = $state<HTMLElement | null>(null);

	const left = $derived(until > 0 ? Math.max(0, Math.ceil((until - now) / 1000)) : 0);

	let waiting: { text: string; bad: boolean }[] = []; // calls of the batch that is coming in
	let shownFor = '';
	let runsUntil = 0; // the box is running to its end until then, on this browser's clock

	function end() {
		over = started ? 'done' : 'silent';
		until = 0;
	}

	// Another device: an empty panel.
	$effect(() => {
		if (name === shownFor) return;
		shownFor = name;
		until = 0;
		started = false;
		over = '';
		lines = [];
		leftOut = 0;
		problem = '';
		waiting = [];
	});

	// The server knows how long the tail still runs. It may have been asked for in another
	// window, or the server may have been started again and have forgotten it.
	$effect(() => {
		void asOf;
		const fromServer = tailS;
		untrack(() => {
			const t = Date.now();
			if (fromServer > 0) {
				if (until === 0) {
					started = false;
					over = '';
				}
				until = t + fromServer * 1000;
			} else if (until - t > 2000) {
				end();
			}
		});
	});

	// The countdown.
	$effect(() => {
		if (until === 0) return;
		const timer = setInterval(() => {
			now = Date.now();
			if (until > 0 && now >= until) end();
		}, 250);
		return () => clearInterval(timer);
	});

	async function start() {
		asking = true;
		problem = '';
		try {
			const a = await askTail(name, SECONDS);
			if (until === 0) {
				started = false;
				lines = [];
				leftOut = 0;
			}
			over = '';
			now = Date.now();
			until = now + (a.until_ms - a.now_ms);
		} catch (e) {
			problem = e instanceof Error && e.name !== 'TypeError' ? `The tail could not be started: ${e.message}.` : 'The server does not answer.';
		} finally {
			asking = false;
		}
	}

	/** One call of this device's tail. The page hands it over from the live stream. */
	export function call(c: CallRow) {
		waiting.push({ text: tailLine(c), bad: isFailed(c.result) });
	}

	/** A batch of this device was stored. Its calls came just before. */
	export async function batch(b: BatchEvent) {
		if (!b.tail) {
			waiting = [];
			return;
		}
		started = true;
		leftOut += b.calls_left_out;
		if (waiting.length === 0) return;
		// Follow the newest line, unless someone has scrolled up to read. While the box is
		// still running to its end from the batch before, it is following too.
		const follow = !box || Date.now() < runsUntil || box.scrollHeight - box.scrollTop - box.clientHeight < 40;
		const added = waiting.length;
		lines = keepLast(lines, waiting, KEEP);
		waiting = [];
		if (!follow) return;
		await tick();
		if (!box) return;
		const end = box.scrollHeight - box.clientHeight;
		const row = box.lastElementChild instanceof HTMLElement ? box.lastElementChild.offsetHeight : 0;
		if (row === 0 || matchMedia('(prefers-reduced-motion: reduce)').matches) {
			box.scrollTop = end;
			return;
		}
		// The new lines run in from below, so that a reader sees calls go by and not one
		// block swapped for another. Start where the reader was: the line that was last is
		// now `added` rows above the end, also when old lines were dropped at the top.
		const from = Math.max(0, end - Math.min(added * row, RUN_SCREENS * box.clientHeight));
		box.scrollTo({ top: from, behavior: 'instant' });
		box.scrollTo({ top: end, behavior: 'smooth' });
		runsUntil = Date.now() + RUN_MS;
	}
</script>

<div class="row between head">
	<h2 id="tail">Live tail</h2>
	<span class="row controls">
		{#if until > 0}
			<span class="g" role="timer">{left} s left</span>
			<button type="button" class="btn" onclick={start} disabled={asking}>More</button>
		{:else}
			<button type="button" class="btn fill" onclick={start} disabled={asking}>Live tail, {SECONDS} s</button>
		{/if}
	</span>
</div>

{#if problem}
	<p class="note" role="alert">{problem}</p>
{/if}

<p class="empty" role="status">
	{#if until > 0 && !started}
		Waiting for the device's next batch. It hears of the tail then: within 10 seconds, unless it was started with a longer --push-every.
	{:else if until > 0}
		Every call of this device, as it is made. Newest at the bottom.
	{:else if over === 'silent'}
		The device did not start a tail in time: it sent no batch since the click. Either it is not running, or it sends less often than every {SECONDS} seconds (--push-every).
	{:else if over === 'done'}
		The tail is over. The device is back to its usual summaries.
	{:else}
		For {SECONDS} seconds the device sends every call, and they show here as they are made.
	{/if}
</p>

{#if started || lines.length > 0}
	<!-- A box that scrolls must take the keyboard's focus, or its lines cannot be reached without a mouse. -->
	<!-- svelte-ignore a11y_no_noninteractive_tabindex -->
	<div class="tail" bind:this={box} tabindex="0" role="region" aria-labelledby="tail">
		<div class="h cols">{TAIL_HEAD}</div>
		{#each lines as l, i (i)}
			<div class={{ e: l.bad }}>{l.text}</div>
		{/each}
		{#if lines.length === 0}
			<div class="h">No call yet.</div>
		{/if}
	</div>
	<p class="empty">
		{#if lines.length >= KEEP}The newest {count(KEEP)} lines are kept.{/if}
		{#if leftOut > 0}{count(leftOut)} calls did not fit into the device's batches and are not shown.{/if}
	</p>
{/if}

<style>

	.btn {
		font: inherit;
		font-weight: 600;
		border: 1px solid var(--accent);
		color: var(--accent);
		background: none;
		border-radius: 6px;
		padding: 4px 12px;
		cursor: pointer;
	}
	.btn.fill {
		background: var(--accent);
		color: #fff;
	}
	.btn:disabled {
		opacity: 0.6;
		cursor: default;
	}
	@media (prefers-color-scheme: dark) {
		.btn.fill {
			color: #10141b;
		}
	}
	.tail {
		margin-top: 8px;
		background: #0e1218;
		color: #d6dde8;
		border-radius: 8px;
		padding: 0 12px 10px;
		font: 12.5px/19px var(--mono);
		overflow: auto;
		/* The column names (35px), 22 whole rows of 19px, and the space below (10px): at
		   the end of the list no row is cut in half under the column names. */
		box-sizing: border-box;
		max-height: 463px;
	}
	.tail div {
		white-space: pre;
		width: max-content;
	}
	/* The column names stay in view while the calls scroll under them. */
	.tail .cols {
		position: sticky;
		top: 0;
		min-width: 100%;
		padding: 10px 0 5px;
		border-bottom: 1px solid #262d3a;
		background: #0e1218;
	}
	.tail .e {
		color: #ff8b7e;
	}
	.tail .h {
		color: #8a94a6;
	}
</style>
