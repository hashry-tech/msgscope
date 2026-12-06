<script lang="ts">
	// One device: what its terminal table would show, plus history and the calls it sent in full.
	import { onMount } from 'svelte';
	import { resolve } from '$app/paths';
	import { page } from '$app/state';
	import { ApiError, devicePath, getJSON, listen } from '#lib/api.ts';
	import type { DeviceAnswer } from '#lib/api.ts';
	import Tail from '#lib/Tail.svelte';
	import { SLOW_US, age, ago, clock, count, dur, isFailed, rate, share, stuck, who } from '#lib/format.ts';

	const SPANS = [5, 15, 60]; // minutes to look back
	const FIRST = 12; // rows of each long table shown before "Show all"

	const name = $derived(page.params.name ?? '');
	let minutes = $state(15);
	let data = $state<DeviceAnswer | null>(null);
	let missing = $state(false);
	let problem = $state('');
	let skew = 0; // the server's clock minus this browser's
	let now = $state(Date.now());
	let allPairs = $state(false);
	let allCalls = $state(false);
	let tail = $state<ReturnType<typeof Tail> | null>(null);

	let asked = 0; // only the newest answer is shown
	let shown = ''; // the device the data on screen belongs to

	async function load(device: string, span: number) {
		if (!device) return;
		const mine = ++asked;
		try {
			const a = await getJSON<DeviceAnswer>(`${devicePath(device)}?minutes=${span}`);
			if (mine !== asked) return;
			skew = a.now_ms - Date.now();
			now = a.now_ms;
			data = a;
			shown = device;
			missing = false;
			problem = '';
		} catch (e) {
			if (mine !== asked) return;
			if (e instanceof ApiError && e.status === 404) {
				missing = true;
				data = null;
				problem = '';
			} else {
				problem = 'The server does not answer. Trying again.';
			}
		}
	}

	// Another device, or another time span: read again.
	$effect(() => {
		if (name !== shown) data = null;
		load(name, minutes);
	});

	onMount(() => {
		// Each batch of this device shows at once. Reading again every few seconds keeps
		// "online, late, offline" true when the device has stopped sending.
		// One stream carries both: every device's rows, and this device's calls while it tails.
		const stop = listen(
			{
				device: (d) => {
					if (d.name === name) load(name, minutes);
				},
				call: (c) => tail?.call(c),
				batch: (b) => tail?.batch(b)
			},
			name
		);
		const tick = setInterval(() => (now = Date.now() + skew), 1000);
		const again = setInterval(() => load(name, minutes), 5000);
		return () => {
			stop();
			clearInterval(tick);
			clearInterval(again);
		};
	});
</script>

<svelte:head>
	<title>{name} · msgscope</title>
</svelte:head>

{#if problem}
	<p class="note" role="status">{problem}</p>
{/if}

{#if missing}
	<h1>{name}</h1>
	<p class="empty">
		No device with this name has sent to this server. This page shows it as soon as one does.
		<a href={resolve('/')}>Back to the fleet</a>
	</p>
{:else if !data}
	<h1>{name}</h1>
	<p class="empty">{problem ? '' : 'Loading.'}</p>
{:else}
	{@const d = data.device}
	<div class="row">
		<span>
			<span class="dot {d.state}" aria-hidden="true"></span>
			<h1>{d.name}</h1>
			{d.state}, last batch {ago(now - d.last_seen_ms)}
		</span>
		<span class="g">{d.release ? `QNX ${d.release}` : ''} {d.machine ?? ''}</span>
		<span class="g">lost events {count(d.lost)} · partial {count(d.partial)} · batches dropped {count(d.dropped_batches)}</span>
	</div>
	{#if d.runs_active >= 2}
		<p class="note" style="margin-top:10px">
			{d.runs_active} devices send under this name, so their calls are mixed here. Give each its own name with
			<code>msgscope --device NAME</code>
		</p>
	{/if}

	<dl class="tiles" style="margin-top:12px">
		<div class="tile"><dt>Calls per second</dt><dd>{rate(d.calls_per_s)}</dd></div>
		<div class="tile"><dt>Failed, last minute</dt><dd>{share(d.failed_share)}</dd></div>
		<div class="tile">
			<dt>Worst call, last 15 min</dt>
			<dd class={{ bad: (d.worst_us ?? 0) >= SLOW_US }}>
				{dur(d.worst_us)}
				{#if d.worst_us != null}<small>{d.worst_client} → {d.worst_server}</small>{/if}
			</dd>
		</div>
		<div class="tile"><dt>Blocked now</dt><dd class={{ bad: stuck(d) }}>{count(d.blocked_now)}</dd></div>
	</dl>

	<Tail bind:this={tail} {name} tailS={data.tail_s} asOf={data.now_ms} />

	<h2 id="blocked">Blocked now</h2>
	{#if d.state === 'offline'}
		<p class="empty">The device is offline. What it last said was blocked is old news, so it is not shown.</p>
	{:else if data.open.length === 0}
		<p class="empty">No call was blocked at the end of the last batch.</p>
	{:else}
		<div class="scroll">
			<table aria-labelledby="blocked">
				<thead>
					<tr>
						<th scope="col">Client</th>
						<th scope="col">Server</th>
						<th scope="col" class="n">For</th>
						<th scope="col">State</th>
					</tr>
				</thead>
				<tbody>
					<!-- By place: two programs of one name can be blocked on one server, and equal keys stop the page. -->
					{#each data.open as o, i (i)}
						<tr>
							<td class="m">{who(o.client, o.ctid)}</td>
							<td class="m">{o.server}</td>
							<td class={['n', { bad: o.age_us >= SLOW_US }]}>{age(o.age_us)}</td>
							<td>{o.received ? 'the server has the message' : 'the server has not taken the message yet'}</td>
						</tr>
					{/each}
				</tbody>
			</table>
		</div>
	{/if}

	<div class="row between head">
		<h2 id="rows">Calls by client, server, type and result</h2>
		<span class="seg" role="group" aria-label="How far to look back">
			{#each SPANS as span (span)}
				<button type="button" aria-pressed={minutes === span} onclick={() => (minutes = span)}>{span} min</button>
			{/each}
		</span>
	</div>
	{#if data.pairs.length === 0}
		<p class="empty">No calls in the last {data.minutes} minutes.</p>
	{:else}
		<div class="scroll">
			<table aria-labelledby="rows">
				<thead>
					<tr>
						<th scope="col">Client</th>
						<th scope="col">Server</th>
						<th scope="col">Type</th>
						<th scope="col">Result</th>
						<th scope="col" class="n">Calls</th>
						<th scope="col" class="n">Avg</th>
						<th scope="col" class="n">Max</th>
					</tr>
				</thead>
				<tbody>
					{#each allPairs ? data.pairs : data.pairs.slice(0, FIRST) as p (p.client + '\n' + p.server + '\n' + p.type + '\n' + p.result)}
						<tr>
							<td class="m">{p.client}</td>
							<td class="m">{p.server}</td>
							<td class="m">{p.type}</td>
							<td class={['m', { bad: isFailed(p.result) }]}>{p.result}</td>
							<td class="n">{count(p.n)}</td>
							<td class="n">{dur(p.avg_us)}</td>
							<td class={['n', { bad: p.max_us >= SLOW_US }]}>{dur(p.max_us)}</td>
						</tr>
					{/each}
				</tbody>
			</table>
		</div>
		{#if data.pairs.length > FIRST}
			<p class="more">
				<button type="button" onclick={() => (allPairs = !allPairs)}>
					{allPairs ? `Show the ${FIRST} slowest` : `Show all ${count(data.pairs.length)} rows`}
				</button>
			</p>
		{/if}
	{/if}

	<h2 id="calls">Calls sent in full: slow, or no reply</h2>
	{#if data.calls.length === 0}
		<p class="empty">This device has sent no slow call and no call without a reply.</p>
	{:else}
		<div class="scroll">
			<table aria-labelledby="calls">
				<thead>
					<tr>
						<th scope="col">Time</th>
						<th scope="col">Client</th>
						<th scope="col">Server</th>
						<th scope="col">Type</th>
						<th scope="col" class="n">Wait</th>
						<th scope="col" class="n">Service</th>
						<th scope="col" class="n">Total</th>
						<th scope="col">Result</th>
					</tr>
				</thead>
				<tbody>
					{#each allCalls ? data.calls : data.calls.slice(0, FIRST) as c, i (i)}
						<tr>
							<td class="m">{clock(c.t_ms)}</td>
							<td class="m">{who(c.client, c.ctid)}</td>
							<td class="m">{who(c.server, c.stid)}</td>
							<td class="m">{c.type}</td>
							<td class="n">{dur(c.wait_us)}</td>
							<td class="n">{dur(c.service_us)}</td>
							<td class={['n', { bad: c.total_us >= SLOW_US }]}>{dur(c.total_us)}</td>
							<td class={['m', { bad: isFailed(c.result) }]}>{c.result}</td>
						</tr>
					{/each}
				</tbody>
			</table>
		</div>
		{#if data.calls.length > FIRST}
			<p class="more">
				<button type="button" onclick={() => (allCalls = !allCalls)}>
					{allCalls ? `Show the ${FIRST} newest` : `Show all ${count(data.calls.length)} calls`}
				</button>
			</p>
		{/if}
	{/if}
{/if}
