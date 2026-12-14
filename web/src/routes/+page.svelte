<script lang="ts">
	// The fleet page: every device that pushes, the worst on top.
	import { onMount } from 'svelte';
	import { resolve } from '$app/paths';
	import { getJSON, listen } from '#lib/api.ts';
	import type { DeviceRow, DevicesAnswer, FleetPair, FleetPairsAnswer } from '#lib/api.ts';
	import { SLOW_US, age, ago, applyDevices, count, dur, rate, share, stuck, totals, warnings } from '#lib/format.ts';

	const EVENTS_EVERY_MS = 500; // live events are put into the table this often
	const MINUTES = 15; // how far "Across the fleet" looks back
	const FIRST = 12; // rows of "Across the fleet" shown before "Show all"

	let devices = $state<DeviceRow[]>([]);
	let pairs = $state<FleetPair[]>([]);
	let loaded = $state(false);
	let pairsLoaded = $state(false);
	let problem = $state('');
	let skew = 0; // the server's clock minus this browser's: "last seen" is counted on the server's
	let now = $state(Date.now());
	let allPairs = $state(false);

	const shownPairs = $derived(allPairs ? pairs : pairs.slice(0, FIRST));
	const sum = $derived(totals(devices));

	async function loadDevices() {
		try {
			const a = await getJSON<DevicesAnswer>('/api/devices');
			skew = a.now_ms - Date.now();
			now = a.now_ms;
			devices = a.devices;
			loaded = true;
			problem = '';
		} catch {
			problem = 'The server does not answer. Trying again.';
		}
	}

	async function loadPairs() {
		try {
			pairs = (await getJSON<FleetPairsAnswer>(`/api/fleet/pairs?minutes=${MINUTES}`)).pairs;
			pairsLoaded = true;
		} catch {
			// loadDevices says when the server does not answer. Until this list has been read
			// once, the page must not claim that there were no calls.
		}
	}

	onMount(() => {
		loadDevices();
		loadPairs();
		// A stored batch shows at once. The list is also read again every few seconds:
		// a device that stops sending makes no event, and still has to turn late.
		// The events are gathered and put in twice a second. With 500 devices about 50 come in a
		// second, and sorting and drawing the table for each one made the page slow to scroll.
		let waiting: DeviceRow[] = [];
		const stop = listen({ device: (d) => waiting.push(d) });
		const putIn = setInterval(() => {
			devices = applyDevices(devices, waiting);
			waiting = [];
		}, EVENTS_EVERY_MS);
		const tick = setInterval(() => (now = Date.now() + skew), 1000);
		const again = setInterval(loadDevices, 5000);
		const againPairs = setInterval(loadPairs, 10_000);
		return () => {
			stop();
			clearInterval(putIn);
			clearInterval(tick);
			clearInterval(again);
			clearInterval(againPairs);
		};
	});
</script>

<svelte:head>
	<title>msgscope fleet</title>
</svelte:head>

<h1 class="sr">Fleet</h1>

{#if problem}
	<p class="note" role="status">{problem}</p>
{/if}

<dl class="tiles">
	<div class="tile"><dt>Devices</dt><dd>{count(sum.devices)}</dd></div>
	<div class="tile"><dt>Online</dt><dd>{count(sum.online)}</dd></div>
	<div class="tile"><dt>Late or offline</dt><dd>{count(sum.away)}</dd></div>
	<div class="tile"><dt>Calls per second</dt><dd>{rate(sum.callsPerS)}</dd></div>
	<div class="tile">
		<dt>Blocked now</dt>
		<dd class={{ bad: sum.stuck > 0 }}>
			{count(sum.blocked)}
			{#if sum.deadlocked > 0}<small>{sum.deadlocked === 1 ? '1 device with a deadlock' : `${count(sum.deadlocked)} devices with a deadlock`}</small>{/if}
		</dd>
	</div>
</dl>

<h2 id="devices">Devices</h2>
{#if devices.length === 0}
	<p class="empty">
		{#if loaded}
			No device has sent yet. On a device, run <code>msgscope --push http://&lt;this machine&gt;:8080</code>
		{:else if !problem}
			Loading.
		{/if}
	</p>
{:else}
	<div class="scroll">
		<table aria-labelledby="devices">
			<thead>
				<tr>
					<th scope="col">Device</th>
					<th scope="col">System</th>
					<th scope="col" class="n">Calls/s</th>
					<th scope="col" class="n">Failed</th>
					<th scope="col">Worst call, last 15 min</th>
					<th scope="col" class="n">Blocked now</th>
					<th scope="col">Last seen</th>
					<th scope="col"><span class="sr">Warnings</span></th>
				</tr>
			</thead>
			<tbody>
				{#each devices as d (d.name)}
					<tr class={{ g: d.state !== 'online' }}>
						<td>
							<span class="dot {d.state}" aria-hidden="true"></span><span class="sr">{d.state}:</span>
							<a href={resolve('/device/[name]', { name: encodeURIComponent(d.name) })}>{d.name}</a>
						</td>
						<td>{d.release ? `QNX ${d.release}` : '-'} {d.machine ?? ''}</td>
						<td class="n">{rate(d.calls_per_s)}</td>
						<td class="n">{share(d.failed_share)}</td>
						<td class="m">
							{#if d.worst_us == null}
								-
							{:else}
								<span class={{ bad: d.worst_us >= SLOW_US }}>{dur(d.worst_us)}</span>
								{d.worst_client} → {d.worst_server}
								{d.worst_type}
							{/if}
						</td>
						<td class={['n', { bad: stuck(d) }]}>
							{count(d.blocked_now)}{#if d.blocked_now > 0}&nbsp;({age(d.oldest_blocked_us)}){/if}
							{#if (d.deadlocked ?? 0) > 0}<span class="pill">deadlock</span>{/if}
						</td>
						<td class={{ warn: d.state === 'late' }}>{ago(now - d.last_seen_ms)}</td>
						<td class="warn">{warnings(d).join(' · ')}</td>
					</tr>
				{/each}
			</tbody>
		</table>
	</div>
{/if}

<h2 id="fleet">Across the fleet, last {MINUTES} minutes</h2>
{#if pairs.length === 0}
	<p class="empty">{pairsLoaded ? `No calls in the last ${MINUTES} minutes.` : ''}</p>
{:else}
	<div class="scroll">
		<table aria-labelledby="fleet">
			<thead>
				<tr>
					<th scope="col">Client</th>
					<th scope="col">Server</th>
					<th scope="col">Type</th>
					<th scope="col" class="n">On devices</th>
					<th scope="col" class="n">Calls</th>
					<th scope="col" class="n">Avg</th>
					<th scope="col" class="n">Max</th>
					<th scope="col" class="n">Failed</th>
				</tr>
			</thead>
			<tbody>
				{#each shownPairs as p (p.client + '\n' + p.server + '\n' + p.type)}
					<tr>
						<td class="m">{p.client}</td>
						<td class="m">{p.server}</td>
						<td class="m">{p.type}</td>
						<td class="n">{count(p.devices)}</td>
						<td class="n">{count(p.n)}</td>
						<td class="n">{dur(p.avg_us)}</td>
						<td class={['n', { bad: p.max_us >= SLOW_US }]}>{dur(p.max_us)}</td>
						<td class={['n', { bad: p.failed > 0 }]}>{count(p.failed)}</td>
					</tr>
				{/each}
			</tbody>
		</table>
	</div>
	{#if pairs.length > FIRST}
		<p class="more">
			<button type="button" onclick={() => (allPairs = !allPairs)}>
				{allPairs ? `Show the ${FIRST} slowest` : `Show all ${count(pairs.length)} rows`}
			</button>
		</p>
	{/if}
{/if}
