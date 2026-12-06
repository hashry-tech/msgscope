<script lang="ts">
	import '../app.css';
	import favicon from '#lib/assets/favicon.svg';
	import { resolve } from '$app/paths';
	import { page } from '$app/state';
	import type { LayoutProps } from './$types';

	let { children }: LayoutProps = $props();

	// On a device's page the bar shows the way back.
	const device = $derived(page.params.name);
</script>

<svelte:head>
	<link rel="icon" href={favicon} />
</svelte:head>

<div class="frame">
	<nav class="bar" aria-label="Where you are">
		<b>msgscope</b>
		{#if device}
			<a href={resolve('/')}>Fleet</a>
			<span aria-hidden="true">›</span>
			<span>{device}</span>
		{:else}
			<span>Fleet</span>
		{/if}
	</nav>
	<main class="pad">
		{@render children()}
	</main>
</div>
