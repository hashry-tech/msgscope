// How the page writes numbers, and how it orders devices. Plain functions with
// no browser in them: `npm test` runs them in Node (web/test/format.test.js).
import type { CallRow, DeviceRow, OpenRow } from './api';

/** A time in microseconds, written as the terminal writes it: 43us, 51.0ms, 10.0s. The same steps as fmt_dur() in src/fmt.c. */
export function dur(us: number | null | undefined): string {
	if (us == null) return '-'; // the device did not know
	if (us < 1000) return `${Math.round(us)}us`;
	if (us < 9_999_950) {
		const tenths = Math.floor((us + 50) / 100);
		return `${Math.floor(tenths / 10)}.${tenths % 10}ms`;
	}
	const tenths = Math.floor((us + 50_000) / 100_000);
	return `${Math.floor(tenths / 10)}.${tenths % 10}s`;
}

/** How long a call has been blocked, in microseconds: 250.0ms, 2.4 s, 3 min, 2.0 h. */
export function age(us: number | null | undefined): string {
	if (us == null) return '-';
	if (us < 1_000_000) return dur(us);
	const tenths = Math.round(us / 100_000);
	if (tenths < 600) return `${Math.floor(tenths / 10)}.${tenths % 10} s`;
	if (us < 3_600_000_000) return `${Math.max(1, Math.floor(us / 60_000_000))} min`;
	return `${(us / 3_600_000_000).toFixed(1)} h`;
}

/** How long ago, from milliseconds: now, 3 s ago, 4 min ago, 2 h ago, 3 d ago. */
export function ago(ms: number): string {
	if (ms < 1000) return 'now';
	if (ms < 60_000) return `${Math.floor(ms / 1000)} s ago`;
	if (ms < 3_600_000) return `${Math.floor(ms / 60_000)} min ago`;
	const hours = Math.floor(ms / 3_600_000);
	if (hours < 48) return `${hours} h ago`;
	return `${Math.floor(hours / 24)} d ago`;
}

/** A whole number with commas: 1,204. */
export function count(n: number): string {
	return String(Math.round(n)).replace(/\B(?=(\d{3})+(?!\d))/g, ',');
}

/** A share from 0 to 1 as a percentage. null: there were no calls. */
export function share(x: number | null | undefined): string {
	if (x == null) return '-';
	if (x <= 0) return '0%';
	if (x < 0.001) return '<0.1%';
	if (x >= 0.9995) return '100%';
	return `${(x * 100).toFixed(1)}%`;
}

/** Calls per second. */
export function rate(x: number): string {
	if (x <= 0) return '0';
	if (x < 0.05) return '<0.1';
	if (x < 10) return x.toFixed(1);
	return count(x);
}

const two = (n: number) => String(n).padStart(2, '0');

/** The time of day of a moment, in the browser's own time zone: 09:41:07. */
export function clock(ms: number): string {
	const d = new Date(ms);
	return `${two(d.getHours())}:${two(d.getMinutes())}:${two(d.getSeconds())}`;
}

/** The time of day with milliseconds: 09:41:19.222. */
export function clockMs(ms: number): string {
	return `${clock(ms)}.${String(new Date(ms).getMilliseconds()).padStart(3, '0')}`;
}

const WHO_WIDTH = 19; // as in the terminal's lines view (src/view_lines.c)

/** One side of a call in a column of fixed width. A long name gives way, its thread id does not: fmt_who_fit() in src/fmt.c. */
function whoFit(name: string, tid: number | null): string {
	const id = tid == null ? '' : `/${tid}`;
	return (name.slice(0, Math.max(0, WHO_WIDTH - id.length)) + id).padEnd(WHO_WIDTH);
}

const tailCols = (time: string, client: string, server: string, type: string, wait: string, service: string, total: string, result: string) =>
	`${time.padEnd(12)}  ${client}  ${server}  ${type.slice(0, 13).padEnd(13)}${wait.padStart(10)}${service.padStart(10)}${total.padStart(10)}  ${result}`;

/** The head of the live tail's lines. */
export const TAIL_HEAD = tailCols('TIME', 'CLIENT'.padEnd(WHO_WIDTH), 'SERVER'.padEnd(WHO_WIDTH), 'TYPE', 'WAIT', 'SERVICE', 'TOTAL', 'RESULT');

/** One call as a line of the live tail: the columns of the terminal's lines view. */
export function tailLine(c: CallRow): string {
	return tailCols(clockMs(c.t_ms), whoFit(c.client, c.ctid), whoFit(c.server, c.stid), c.type, dur(c.wait_us), dur(c.service_us), dur(c.total_us), c.result);
}

/** The list with `more` at its end, cut to its last `max` items. */
export function keepLast<T>(list: T[], more: T[], max: number): T[] {
	const all = list.concat(more);
	return all.length > max ? all.slice(all.length - max) : all;
}

/** One side of a call, as the terminal's lines view writes it: demo_client/1. */
export function who(name: string, tid: number | null | undefined): string {
	return tid == null ? name : `${name}/${tid}`;
}

const notFailed = new Set(['ok', 'reply', 'status', '-', 'ENOENT']);

/** Does this result count as a failed call? The server's rule (failedCall in server/store_read.go). */
export function isFailed(result: string): boolean {
	return !notFailed.has(result);
}

const some = (n: number, one: string, many: string) => `${count(n)} ${n === 1 ? one : many}`;

/** What is wrong with a device, for the last column of the fleet table. */
export function warnings(d: DeviceRow): string[] {
	const out: string[] = [];
	if (d.runs_active >= 2) out.push(`${d.runs_active} devices use this name`);
	if (d.dropped_batches > 0) out.push(some(d.dropped_batches, 'batch dropped', 'batches dropped'));
	if (d.lost > 0) out.push(some(d.lost, 'event lost', 'events lost'));
	return out;
}

/** The worst first, in the order GET /api/devices gives: sending before offline, then a deadlock, then calls blocked now, then the longest call, then the name. */
export function sortDevices(rows: DeviceRow[]): DeviceRow[] {
	const worst = (d: DeviceRow) => d.worst_us ?? -1;
	const deadlock = (d: DeviceRow) => (d.deadlocked ?? 0) > 0;
	return [...rows].sort((a, b) => {
		const offA = a.state === 'offline', offB = b.state === 'offline';
		if (offA !== offB) return offA ? 1 : -1;
		if (deadlock(a) !== deadlock(b)) return deadlock(a) ? -1 : 1;
		if (a.blocked_now !== b.blocked_now) return b.blocked_now - a.blocked_now;
		if (worst(a) !== worst(b)) return worst(b) - worst(a);
		return a.name < b.name ? -1 : a.name > b.name ? 1 : 0;
	});
}

/**
 * Puts the rows of live events into the list, each in place of its device's old row or as a new
 * device, with one sort for all. Of two rows of one device the later counts. With no event the
 * list comes back as it is.
 */
export function applyDevices(rows: DeviceRow[], changed: DeviceRow[]): DeviceRow[] {
	if (changed.length === 0) return rows;
	const newest = new Map(changed.map((d) => [d.name, d]));
	return sortDevices([...rows.filter((r) => !newest.has(r.name)), ...newest.values()]);
}

/** A call or a time this long, in microseconds, is shown in red. */
export const SLOW_US = 1_000_000;

/**
 * Has this device a call that has been blocked for a second or more, or a deadlock? A batch often
 * ends while a call is on its way: that is not it. A deadlock counts whatever its age: the device
 * reports one only after it has lasted a second, and it never ends by itself.
 */
export function stuck(d: DeviceRow): boolean {
	if ((d.deadlocked ?? 0) > 0) return true;
	return d.blocked_now > 0 && (d.oldest_blocked_us ?? 0) >= SLOW_US;
}

/** The fleet added up, for the tiles on top of the page. `stuck` is the number of devices with a stuck call, `deadlocked` of those with a deadlock. */
export function totals(rows: DeviceRow[]) {
	let online = 0, callsPerS = 0, blocked = 0, stuckDevices = 0, deadlocked = 0;
	for (const d of rows) {
		if (d.state === 'online') online++;
		callsPerS += d.calls_per_s;
		blocked += d.blocked_now;
		if (stuck(d)) stuckDevices++;
		if ((d.deadlocked ?? 0) > 0) deadlocked++;
	}
	return { devices: rows.length, online, away: rows.length - online, callsPerS, blocked, stuck: stuckDevices, deadlocked };
}

// ---- chains and deadlocks

/** A call's share of its top call's time, in whole percent as the terminal's chains view writes it: 18%. Nothing for a call with no tree. */
export function sharePct(x: number | null | undefined): string {
	return x == null ? '' : `${Math.round(x * 100)}%`;
}

/** The first line of the deadlock box. The terminal says the same. */
export function deadlockText(calls: number): string {
	return calls === 1 ? 'Deadlock: 1 call can never end by itself.' : `Deadlock: ${count(calls)} calls can never end by themselves.`;
}

/** The blocked calls that are in a deadlock, one list per deadlock, in the order the server gives them: who waits on whom. */
export function deadlocks(open: OpenRow[]): OpenRow[][] {
	const groups = new Map<number, OpenRow[]>();
	for (const o of open) {
		if (!o.deadlock) continue;
		const g = groups.get(o.deadlock);
		if (g) g.push(o);
		else groups.set(o.deadlock, [o]);
	}
	return [...groups.values()];
}

const isTop = (c: CallRow) => !c.depth;

/** How many top calls the list holds: its trees. */
export function topCalls(calls: CallRow[]): number {
	return calls.filter(isTop).length;
}

/** The rows of the first `n` trees: a tree is shown whole or not at all. */
export function firstTrees(calls: CallRow[], n: number): CallRow[] {
	let tops = 0;
	for (let i = 0; i < calls.length; i++) {
		if (isTop(calls[i]) && ++tops > n) return calls.slice(0, i);
	}
	return calls;
}

/** For each row: is it where its tree spent the most time? The row with the largest own time of a tree of two or more; the first of them. */
export function slowestParts(calls: CallRow[]): boolean[] {
	const out = calls.map(() => false);
	for (let start = 0; start < calls.length; ) {
		let end = start + 1;
		while (end < calls.length && !isTop(calls[end])) end++;
		if (end - start >= 2) {
			let most = start;
			for (let i = start + 1; i < end; i++) {
				if ((calls[i].own_us ?? calls[i].total_us) > (calls[most].own_us ?? calls[most].total_us)) most = i;
			}
			out[most] = true;
		}
		start = end;
	}
	return out;
}
