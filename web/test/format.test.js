// Tests for the page's own logic: how numbers are written and how devices are ordered.
// Run with `npm test` in web/. It uses Node's own test runner: nothing to install.
import assert from 'node:assert/strict';
import test from 'node:test';
import {
	age,
	ago,
	applyDevices,
	clock,
	clockMs,
	count,
	deadlockText,
	deadlocks,
	dur,
	firstTrees,
	isFailed,
	keepLast,
	rate,
	share,
	sharePct,
	slowestParts,
	sortDevices,
	stuck,
	TAIL_HEAD,
	tailLine,
	topCalls,
	totals,
	warnings,
	who
} from '../src/lib/format.ts';

const device = (over = {}) => ({
	name: 'car-1',
	state: 'online',
	first_seen_ms: 0,
	last_seen_ms: 0,
	release: '8.0.0',
	machine: 'x86pc',
	calls_per_s: 1,
	failed_share: 0,
	worst_us: 100,
	worst_client: 'a',
	worst_server: 'b',
	worst_type: 'read',
	blocked_now: 0,
	oldest_blocked_us: null,
	lost: 0,
	partial: 0,
	dropped_batches: 0,
	runs_active: 1,
	...over
});

test('dur writes a time the way the terminal does', () => {
	// the same steps as fmt_dur() in src/fmt.c, which takes nanoseconds
	assert.equal(dur(0), '0us');
	assert.equal(dur(43), '43us');
	assert.equal(dur(999), '999us');
	assert.equal(dur(1000), '1.0ms');
	assert.equal(dur(1849), '1.8ms');
	assert.equal(dur(51_049), '51.0ms');
	assert.equal(dur(51_050), '51.1ms');
	assert.equal(dur(3_001_200), '3001.2ms');
	assert.equal(dur(9_999_949), '9999.9ms');
	assert.equal(dur(9_999_950), '10.0s');
	assert.equal(dur(61_250_000), '61.3s');
	assert.equal(dur(null), '-'); // the device did not know
	assert.equal(dur(undefined), '-');
});

test('age writes how long a call has been blocked', () => {
	assert.equal(age(900), '900us');
	assert.equal(age(250_000), '250.0ms');
	assert.equal(age(2_400_000), '2.4 s');
	assert.equal(age(59_940_000), '59.9 s');
	assert.equal(age(60_000_000), '1 min');
	assert.equal(age(3_599_000_000), '59 min');
	assert.equal(age(7_200_000_000), '2.0 h');
	assert.equal(age(null), '-');
});

test('ago writes when a device last sent', () => {
	assert.equal(ago(-500), 'now'); // the clocks differ by a little
	assert.equal(ago(900), 'now');
	assert.equal(ago(3_400), '3 s ago');
	assert.equal(ago(59_999), '59 s ago');
	assert.equal(ago(60_000), '1 min ago');
	assert.equal(ago(59 * 60_000), '59 min ago');
	assert.equal(ago(2 * 3_600_000), '2 h ago');
	assert.equal(ago(47 * 3_600_000), '47 h ago');
	assert.equal(ago(72 * 3_600_000), '3 d ago');
});

test('share, rate and count', () => {
	assert.equal(share(null), '-'); // no calls: no share
	assert.equal(share(0), '0%');
	assert.equal(share(0.0004), '<0.1%');
	assert.equal(share(0.0916), '9.2%');
	assert.equal(share(1), '100%');

	assert.equal(rate(0), '0');
	assert.equal(rate(0.04), '<0.1');
	assert.equal(rate(2.5), '2.5');
	assert.equal(rate(14.45), '14');
	assert.equal(rate(1234.6), '1,235');

	assert.equal(count(0), '0');
	assert.equal(count(999), '999');
	assert.equal(count(1204), '1,204');
	assert.equal(count(20_518_003), '20,518,003');
});

test('clock writes the time of day, in the browser\'s own time zone', () => {
	const t = new Date(2026, 11, 4, 9, 41, 7).getTime();
	assert.equal(clock(t), '09:41:07');
});

test('who names one side of a call', () => {
	assert.equal(who('demo_client', 1), 'demo_client/1');
	assert.equal(who('demo_server', null), 'demo_server'); // the thread was not known
});

test('isFailed follows the server\'s rule', () => {
	for (const ok of ['ok', 'reply', 'status', '-', 'ENOENT']) assert.equal(isFailed(ok), false, ok);
	for (const bad of ['ETIMEDOUT', 'unblocked', 'EACCES', 'errno 300']) assert.equal(isFailed(bad), true, bad);
});

test('warnings says what is wrong with a device', () => {
	assert.deepEqual(warnings(device()), []);
	assert.deepEqual(warnings(device({ runs_active: 2 })), ['2 devices use this name']);
	assert.deepEqual(warnings(device({ dropped_batches: 1 })), ['1 batch dropped']);
	assert.deepEqual(warnings(device({ dropped_batches: 12, lost: 3400 })), ['12 batches dropped', '3,400 events lost']);
	assert.deepEqual(warnings(device({ lost: 1 })), ['1 event lost']);
});

test('stuck: a call blocked for a second or more, not one that is just on its way', () => {
	assert.equal(stuck(device()), false);
	assert.equal(stuck(device({ blocked_now: 1, oldest_blocked_us: 50_900 })), false); // caught mid-call at the end of a batch
	assert.equal(stuck(device({ blocked_now: 1, oldest_blocked_us: 999_999 })), false);
	assert.equal(stuck(device({ blocked_now: 1, oldest_blocked_us: 1_000_000 })), true);
	assert.equal(stuck(device({ blocked_now: 3, oldest_blocked_us: 2_400_000 })), true);
	assert.equal(totals([device({ blocked_now: 1, oldest_blocked_us: 50_900 })]).stuck, 0);
	assert.equal(totals([device({ blocked_now: 2, oldest_blocked_us: 2_400_000 }), device()]).stuck, 1);
});

test('sortDevices puts the worst first, as GET /api/devices does', () => {
	const rows = [
		device({ name: 'quiet' }),
		device({ name: 'gone', state: 'offline', blocked_now: 0, worst_us: null }),
		device({ name: 'slow', worst_us: 3_000_000 }),
		device({ name: 'late-one', state: 'late', worst_us: 500 }),
		device({ name: 'stuck', blocked_now: 2 }),
		device({ name: 'also-quiet' }),
		device({ name: 'no-calls', worst_us: null })
	];
	const before = rows.map((r) => r.name).join();
	assert.deepEqual(
		sortDevices(rows).map((r) => r.name),
		['stuck', 'slow', 'late-one', 'also-quiet', 'quiet', 'no-calls', 'gone']
	);
	assert.equal(rows.map((r) => r.name).join(), before, 'the list given is left as it was');
});

test('applyDevices puts a live event into the list', () => {
	const list = [device({ name: 'a' }), device({ name: 'b' })];
	let next = applyDevices(list, [device({ name: 'b', blocked_now: 1 })]); // b sent: its row is replaced, and moves up
	assert.deepEqual(next.map((r) => [r.name, r.blocked_now]), [['b', 1], ['a', 0]]);
	next = applyDevices(next, [device({ name: 'c', worst_us: 99_000 })]); // a device never seen before
	assert.deepEqual(next.map((r) => r.name), ['b', 'c', 'a']);
	assert.equal(list.length, 2, 'the list given is left as it was');
});

test('applyDevices puts many live events in at once', () => {
	// With 500 devices about 50 events come in a second: the page gathers them and sorts once.
	const list = [device({ name: 'a' }), device({ name: 'b' }), device({ name: 'c' })];
	const next = applyDevices(list, [
		device({ name: 'b', worst_us: 5_000 }),
		device({ name: 'd', blocked_now: 2 }), // a device never seen before
		device({ name: 'b', worst_us: 70_000 }) // b sent twice: the later row counts
	]);
	assert.deepEqual(next.map((r) => [r.name, r.blocked_now, r.worst_us]), [
		['d', 2, 100],
		['b', 0, 70_000],
		['a', 0, 100],
		['c', 0, 100]
	]);
	assert.equal(list.length, 3, 'the list given is left as it was');
	assert.equal(applyDevices(list, []), list, 'no event, no new list: nothing is drawn again');
});

test('totals adds the fleet up', () => {
	assert.deepEqual(totals([]), { devices: 0, online: 0, away: 0, callsPerS: 0, blocked: 0, stuck: 0, deadlocked: 0 });
	assert.deepEqual(
		totals([
			device({ calls_per_s: 131, blocked_now: 1 }),
			device({ calls_per_s: 118.5 }),
			device({ state: 'late', calls_per_s: 2 }),
			device({ state: 'offline', calls_per_s: 0 })
		]),
		{ devices: 4, online: 2, away: 2, callsPerS: 251.5, blocked: 1, stuck: 0, deadlocked: 0 }
	);
	// devices with a deadlock are counted, however many of their calls are in it
	const t = totals([device({ blocked_now: 3, deadlocked: 3 }), device({ blocked_now: 2, deadlocked: 2 }), device({ blocked_now: 1 })]);
	assert.equal(t.deadlocked, 2);
	assert.equal(t.stuck, 2);
});

const call = (over = {}) => ({
	t_ms: new Date(2026, 11, 4, 9, 41, 19, 22).getTime(),
	client: 'demo_client',
	ctid: 1,
	server: 'demo_server',
	stid: 1,
	type: '0x200',
	result: 'ok',
	wait_us: 1,
	service_us: 50_200,
	total_us: 50_300,
	...over
});

test('clockMs writes the time of day with milliseconds', () => {
	assert.equal(clockMs(new Date(2026, 11, 4, 9, 41, 19, 22).getTime()), '09:41:19.022');
	assert.equal(clockMs(new Date(2026, 11, 4, 23, 5, 0, 999).getTime()), '23:05:00.999');
});

test('tailLine writes a call as the terminal\'s lines view does, in fixed columns', () => {
	assert.equal(
		TAIL_HEAD,
		'TIME          CLIENT               SERVER               TYPE               WAIT   SERVICE     TOTAL  RESULT'
	);
	assert.equal(
		tailLine(call()),
		'09:41:19.022  demo_client/1        demo_server/1        0x200               1us    50.2ms    50.3ms  ok'
	);
	// what the device did not know: no thread id, and a dash for a time
	assert.equal(
		tailLine(call({ stid: null, wait_us: null, service_us: null, total_us: 100_900, result: 'ETIMEDOUT' })),
		'09:41:19.022  demo_client/1        demo_server          0x200                 -         -   100.9ms  ETIMEDOUT'
	);
	// a long name gives way, its thread id does not: the same rule as fmt_who_fit() in src/fmt.c
	const long = tailLine(call({ client: 'io-sock', ctid: 34, server: 'procnto-smp-instr', stid: 16, type: 'combine_close' }));
	assert.equal(long, '09:41:19.022  io-sock/34           procnto-smp-inst/16  combine_close       1us    50.2ms    50.3ms  ok');
	assert.equal(tailLine(call()).indexOf('ok'), TAIL_HEAD.indexOf('RESULT')); // the columns line up with the head
});

test('keepLast adds new lines at the end and drops the oldest over the limit', () => {
	assert.deepEqual(keepLast([1, 2, 3], [4, 5], 500), [1, 2, 3, 4, 5]);
	assert.deepEqual(keepLast([1, 2, 3], [4, 5], 4), [2, 3, 4, 5]);
	assert.deepEqual(keepLast([1, 2, 3], [4, 5, 6, 7, 8], 3), [6, 7, 8]); // more new ones than fit
	assert.deepEqual(keepLast([], [], 3), []);
	const old = [1, 2];
	keepLast(old, [3], 2);
	assert.deepEqual(old, [1, 2], 'the list given is left as it was');
});

// ---- chains and deadlocks

test('stuck is true with a deadlock', () => {
	// its calls may be young: a deadlock is reported after one second, and never ends by itself
	assert.equal(stuck(device({ blocked_now: 2, oldest_blocked_us: 400_000, deadlocked: 2 })), true);
	assert.equal(stuck(device({ blocked_now: 2, oldest_blocked_us: 400_000, deadlocked: 0 })), false);
	assert.equal(stuck(device({ blocked_now: 2, oldest_blocked_us: 400_000 })), false); // an older server does not say
});

test('a deadlocked device sorts first', () => {
	const rows = [
		device({ name: 'many-blocked', blocked_now: 9 }),
		device({ name: 'deadlock', blocked_now: 2, deadlocked: 2 }),
		device({ name: 'gone', state: 'offline', deadlocked: 0 }),
		device({ name: 'quiet' })
	];
	assert.deepEqual(sortDevices(rows).map((r) => r.name), ['deadlock', 'many-blocked', 'quiet', 'gone']); // as GET /api/devices does
	const next = applyDevices(rows, [device({ name: 'quiet', blocked_now: 1, deadlocked: 1 })]); // a live event brings one
	assert.deepEqual(next.map((r) => r.name).slice(0, 2), ['deadlock', 'quiet']);
});

test('sharePct', () => {
	assert.equal(sharePct(0.181), '18%'); // whole percent, as the terminal's chains view
	assert.equal(sharePct(0.819), '82%');
	assert.equal(sharePct(0), '0%');
	assert.equal(sharePct(1), '100%');
	assert.equal(sharePct(3), '300%'); // a call inside ran on after its top call timed out
	assert.equal(sharePct(null), ''); // a call with no tree has no share
	assert.equal(sharePct(undefined), ''); // an older server
});

test('deadlockText', () => {
	assert.equal(deadlockText(3), 'Deadlock: 3 calls can never end by themselves.');
	assert.equal(deadlockText(1), 'Deadlock: 1 call can never end by itself.');
});

const tree = (rows) => rows.map(([depth, own_us, over = {}], i) => call({ id: i + 1, depth, own_us, share: null, ...over }));

test('firstTrees cuts the list after whole trees, and topCalls counts them', () => {
	const calls = tree([[0, 5], [1, 3], [2, 1], [0, 9], [0, 4], [1, 2]]);
	assert.equal(topCalls(calls), 3);
	assert.deepEqual(firstTrees(calls, 1).map((c) => c.id), [1, 2, 3]); // a tree is never shown in part
	assert.deepEqual(firstTrees(calls, 2).map((c) => c.id), [1, 2, 3, 4]);
	assert.equal(firstTrees(calls, 3).length, 6);
	assert.equal(firstTrees(calls, 99).length, 6);
	const old = [call(), call(), call()]; // an older server: no depth, every row is a top call
	assert.equal(topCalls(old), 3);
	assert.equal(firstTrees(old, 2).length, 2);
});

test('slowestParts marks where each tree spent the most time', () => {
	const calls = tree([[0, 11], [1, 50], [0, 9], [0, 7], [1, 7], [1, 2]]);
	// tree 1: the call inside. A single call: none. Tree 3: a tie goes to the first.
	assert.deepEqual(slowestParts(calls), [false, true, false, true, false, false]);
	assert.deepEqual(slowestParts([call(), call()]), [false, false]);
});

test('deadlocks groups the blocked calls that block each other', () => {
	const open = [
		{ client: 'a', ctid: 1, server: 'b', age_us: 5, received: true, stid: 1, deadlock: 1 },
		{ client: 'b', ctid: 1, server: 'a', age_us: 4, received: false, stid: null, deadlock: 1 },
		{ client: 'x', ctid: 1, server: 'y', age_us: 3, received: true, stid: 2, deadlock: 2 },
		{ client: 'slow', ctid: 1, server: 'z', age_us: 9, received: true, stid: 1, deadlock: 0 },
		{ client: 'old', ctid: 1, server: 'z', age_us: 9, received: true } // an older server
	];
	assert.deepEqual(deadlocks(open).map((g) => g.map((o) => o.client)), [['a', 'b'], ['x']]);
	assert.deepEqual(deadlocks([]), []);
});
