// What the Go server gives the page (server/api.go and server/live.go).

export type DeviceState = 'online' | 'late' | 'offline';

/** One device, as GET /api/devices lists it. */
export type DeviceRow = {
	name: string;
	state: DeviceState;
	first_seen_ms: number;
	last_seen_ms: number;
	release: string | null;
	machine: string | null;
	calls_per_s: number;
	failed_share: number | null;
	worst_us: number | null;
	worst_client: string | null;
	worst_server: string | null;
	worst_type: string | null;
	blocked_now: number;
	oldest_blocked_us: number | null;
	/** How many of the blocked calls are in a deadlock: they can never end by themselves. An older server does not say. */
	deadlocked?: number;
	lost: number;
	partial: number;
	dropped_batches: number;
	runs_active: number;
};

/** The calls of one client, server, type and result on one device. */
export type PairRow = {
	client: string;
	server: string;
	type: string;
	result: string;
	n: number;
	avg_us: number;
	max_us: number;
};

/** A call that was blocked at the end of the device's newest batch. */
export type OpenRow = {
	client: string;
	ctid: number;
	server: string;
	age_us: number;
	received: boolean;
	/** The server thread that has the message. null: none has. An older server does not say. */
	stid?: number | null;
	/** The number of the deadlock the call is in, from 1. 0: none. */
	deadlock?: number;
};

/**
 * One call in full. null where the device did not know.
 *
 * The device page gets its calls as trees: a top call (depth 0), then the calls made inside it.
 * The last five fields say where a row stands. An older server sends none of them, and a line of
 * the live tail has no tree: such rows are top calls.
 */
export type CallRow = {
	t_ms: number;
	client: string;
	ctid: number | null;
	server: string;
	stid: number | null;
	type: string;
	result: string;
	wait_us: number | null;
	service_us: number | null;
	total_us: number;
	/** The stored row's number. 0 for a line of the live tail. */
	id?: number;
	/** 0 for a top call, 1 for a call made inside it, and so on. */
	depth?: number;
	/** The device is not sure this call was made inside the one above it. */
	guess?: boolean;
	/** total_us less the calls directly inside it. */
	own_us?: number;
	/** own_us as a part of the top call's total_us, from 0. null: the call has no tree. */
	share?: number | null;
};

/** One client, server and type across all devices. */
export type FleetPair = {
	client: string;
	server: string;
	type: string;
	devices: number;
	n: number;
	failed: number;
	avg_us: number;
	max_us: number;
};

export type DevicesAnswer = { now_ms: number; devices: DeviceRow[] };
export type FleetPairsAnswer = { now_ms: number; minutes: number; pairs: FleetPair[] };
/** A batch of the device that is tailed was stored. Its calls, if it was a tail batch, came just before. */
export type BatchEvent = { tail: boolean; calls: number; calls_left_out: number };

/** The answer to asking for a live tail. */
export type TailAnswer = { now_ms: number; device: string; seconds: number; until_ms: number };

export type DeviceAnswer = {
	now_ms: number;
	device: DeviceRow;
	/** Seconds left of a live tail that was asked for. 0: none. */
	tail_s: number;
	minutes: number;
	pairs: PairRow[];
	open: OpenRow[];
	calls: CallRow[];
};

/** An answer of the server that is not a 200. */
export class ApiError extends Error {
	status: number;
	constructor(status: number, text: string) {
		super(text);
		this.status = status;
	}
}

/** GET a path of the API. Throws ApiError when the server says no, and TypeError when it cannot be reached. */
export async function getJSON<T>(path: string): Promise<T> {
	const res = await fetch(path, { headers: { accept: 'application/json' } });
	if (!res.ok) {
		let text = `the server answered ${res.status}`;
		try {
			const body = await res.json();
			if (typeof body?.error === 'string') text = body.error;
		} catch {
			// not JSON: keep the plain line
		}
		throw new ApiError(res.status, text);
	}
	return res.json() as Promise<T>;
}

export const devicePath = (name: string) => `/api/devices/${encodeURIComponent(name)}`;

/** Asks the server to have this device tail for `seconds`. The device hears of it with its next batch. */
export async function askTail(name: string, seconds: number): Promise<TailAnswer> {
	const res = await fetch(`${devicePath(name)}/tail`, {
		method: 'POST',
		headers: { 'content-type': 'application/json', accept: 'application/json' },
		body: JSON.stringify({ seconds })
	});
	const body = await res.json().catch(() => null);
	if (!res.ok) throw new ApiError(res.status, typeof body?.error === 'string' ? body.error : `the server answered ${res.status}`);
	return body as TailAnswer;
}

type LiveHandlers = {
	/** A batch of this device was just stored: its new row. */
	device?: (d: DeviceRow) => void;
	/** One call of the device that is tailed. */
	call?: (c: CallRow) => void;
	/** A batch of the device that is tailed was stored. */
	batch?: (b: BatchEvent) => void;
	/** The stream opened (true) or broke (false). The browser connects again by itself. */
	connected?: (yes: boolean) => void;
};

/** Listens on GET /api/live. Gives back the function that stops it. */
export function listen(handlers: LiveHandlers, tail?: string): () => void {
	const url = tail ? `/api/live?tail=${encodeURIComponent(tail)}` : '/api/live';
	let source: EventSource;
	let again: ReturnType<typeof setTimeout> | undefined;
	let stopped = false;
	const open = () => {
		source = new EventSource(url);
		source.onopen = () => handlers.connected?.(true);
		source.onerror = () => {
			handlers.connected?.(false);
			// After a lost connection the browser connects again by itself. After an answer that
			// is not a stream (a proxy's 502 while the server restarts) it gives up for good:
			// then a new one is opened here.
			if (source.readyState === EventSource.CLOSED && !stopped) {
				clearTimeout(again);
				again = setTimeout(open, 3000);
			}
		};
		source.addEventListener('device', (e) => handlers.device?.(JSON.parse((e as MessageEvent).data)));
		source.addEventListener('call', (e) => handlers.call?.(JSON.parse((e as MessageEvent).data)));
		source.addEventListener('batch', (e) => handlers.batch?.(JSON.parse((e as MessageEvent).data)));
	};
	open();
	return () => {
		stopped = true;
		clearTimeout(again);
		source.close();
	};
}
