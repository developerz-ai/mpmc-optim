/** The C interface through bun:ffi: `bun bun_test.ts <shared library>`. The main thread creates a
 * queue of each kind, and Workers share it by its address: every element arrives once, in its
 * producer's order. */
import { dlopen, FFIType, type Pointer } from 'bun:ffi';
import { isMainThread, parentPort, Worker, workerData } from 'node:worker_threads';

const OK = 0;
const CLOSED = 3;
const TIMEOUT = 4;
const INVALID = 5;
const FOREVER = 0xffffffffffffffffn;
const KINDS = { bounded: 0, lockFree: 1, elastic: 2, sharded: 3 } as const;
const PER_PRODUCER = 20_000;
const PRODUCERS = 2;
const CONSUMERS = 2;

const { ptr, u32, i32, u64, i64_fast, cstring } = FFIType;
const open = (path: string) =>
  dlopen(path, {
    mpmc_create: { args: [ptr, ptr], returns: i32 },
    mpmc_options_problem: { args: [ptr], returns: cstring },
    mpmc_destroy: { args: [ptr] },
    mpmc_push: { args: [ptr, ptr], returns: i32 },
    mpmc_pop: { args: [ptr, ptr], returns: i32 },
    mpmc_pop_for: { args: [ptr, ptr, u64], returns: i32 },
    mpmc_try_push_n: { args: [ptr, ptr, u64], returns: i64_fast },
    mpmc_try_pop_n: { args: [ptr, ptr, u64], returns: i64_fast },
    mpmc_close: { args: [ptr], returns: i32 },
    mpmc_open_producer: { args: [ptr, ptr], returns: i32 },
    mpmc_open_consumer: { args: [ptr, ptr], returns: i32 },
    mpmc_capacity: { args: [ptr], returns: u64 },
    mpmc_parts: { args: [ptr], returns: u32 },
    mpmc_status_string: { args: [i32], returns: cstring },
    mpmc_abi_version: { args: [], returns: u32 },
  }).symbols;

type Library = ReturnType<typeof open>;
type Task = { path: string; address: number; role: 'produce' | 'consume'; id: number };
type Received = { count: number; perProducer: number[] };

const check = (condition: boolean, what: string) => {
  if (!condition) throw new Error(`check failed: ${what}`);
};

function produce(mpmc: Library, queue: Pointer, id: number) {
  const item = new BigUint64Array(1);
  for (let sequence = 0; sequence < PER_PRODUCER; sequence++) {
    item[0] = (BigInt(id) << 32n) | BigInt(sequence);
    check(mpmc.mpmc_push(queue, item) === OK, 'push');
  }
}

function consume(mpmc: Library, queue: Pointer): Received {
  const item = new BigUint64Array(1);
  const next = new Array<number>(PRODUCERS).fill(0);
  const received: Received = { count: 0, perProducer: new Array(PRODUCERS).fill(0) };
  for (;;) {
    const status = mpmc.mpmc_pop(queue, item);
    if (status === CLOSED) return received;
    check(status === OK, 'pop');
    const producer = Number((item[0] ?? 0n) >> 32n);
    const sequence = Number((item[0] ?? 0n) & 0xffffffffn);
    check(sequence >= (next[producer] ?? Number.POSITIVE_INFINITY), 'producer order');
    next[producer] = sequence + 1;
    received.perProducer[producer] = (received.perProducer[producer] ?? 0) + 1;
    received.count++;
  }
}

/** The pointer a function writes through its last argument. */
function pointerFrom(mpmc: Library, call: (out: BigUint64Array) => number): Pointer {
  const out = new BigUint64Array(1);
  const status = call(out);
  check(status === OK, `${mpmc.mpmc_status_string(status)}`);
  return Number(out[0]) as Pointer;
}

/** `size` is the struct as this program knows it: 32 bytes in version 1. */
function createQueue(
  mpmc: Library,
  { capacity, elementSize, kind = KINDS.bounded, parts = 0, size = 40 }: Record<string, number>,
) {
  const options = new Uint8Array(size);
  const fields = new DataView(options.buffer);
  fields.setUint32(0, size, true); // struct_size
  fields.setBigUint64(8, BigInt(capacity ?? 0), true);
  fields.setUint32(16, elementSize ?? 0, true);
  if (size > 32) {
    fields.setUint32(32, kind ?? 0, true);
    fields.setUint32(36, parts ?? 0, true);
  }
  return pointerFrom(mpmc, (out) => mpmc.mpmc_create(options, out));
}

function onOneThread(mpmc: Library) {
  check(mpmc.mpmc_abi_version() >= 3, 'abi version');
  const zeroed = new Uint8Array(32);
  check(mpmc.mpmc_create(zeroed, new BigUint64Array(1)) === INVALID, 'zeroed options');
  check(`${mpmc.mpmc_options_problem(zeroed)}`.startsWith('struct_size must'), 'what is wrong');
  const queue = createQueue(mpmc, { capacity: 5, elementSize: 3, size: 32 });
  check(mpmc.mpmc_capacity(queue) === 8n, 'capacity');
  const items = new Uint8Array(6 * 3).map((_, i) => i);
  check(mpmc.mpmc_try_push_n(queue, items, 6) === 6, 'push_n');
  const out = new Uint8Array(6 * 3);
  check(mpmc.mpmc_try_pop_n(queue, out, 6) === 6, 'pop_n');
  check(Bun.deepEquals(items, out), 'bytes');
  check(mpmc.mpmc_pop_for(queue, out, 1000) === TIMEOUT, 'timeout');
  mpmc.mpmc_close(queue);
  check(mpmc.mpmc_pop_for(queue, out, FOREVER) === CLOSED, 'closed');
  check(mpmc.mpmc_try_pop_n(queue, out, 6) === -CLOSED, 'negated status');
  mpmc.mpmc_destroy(queue);

  const sharded = createQueue(mpmc, { capacity: 5, elementSize: 3, kind: KINDS.sharded, parts: 2 });
  check(mpmc.mpmc_parts(sharded) === 2 && mpmc.mpmc_capacity(sharded) === 16n, 'parts');
  check(mpmc.mpmc_push(sharded, items) === INVALID, 'a sharded queue is used through ends');
  mpmc.mpmc_destroy(sharded);
}

const run = (task: Task) =>
  new Promise<Received | undefined>((resolve, reject) => {
    const worker = new Worker(new URL(import.meta.url), { workerData: task });
    worker.once('message', resolve);
    worker.once('error', reject);
  });

async function acrossWorkers(mpmc: Library, path: string, kind: number) {
  const parts = kind >= KINDS.elastic ? 2 : 0;
  const queue = createQueue(mpmc, { capacity: 64, elementSize: 8, kind, parts });
  const start = (role: Task['role'], count: number) =>
    Array.from({ length: count }, (_, id) => run({ path, address: queue, role, id }));
  const consumers = start('consume', CONSUMERS);
  await Promise.all(start('produce', PRODUCERS));
  check(mpmc.mpmc_close(queue) === OK, 'close');
  const received = await Promise.all(consumers);
  for (let producer = 0; producer < PRODUCERS; producer++) {
    const total = received.reduce((sum, r) => sum + (r?.perProducer[producer] ?? 0), 0);
    check(total === PER_PRODUCER, `kind ${kind}, producer ${producer}: ${total} elements arrived`);
  }
  mpmc.mpmc_destroy(queue);
  return received.map((r) => r?.count);
}

if (isMainThread) {
  const path = process.argv[2];
  if (!path) throw new Error('usage: bun bun_test.ts <shared library>');
  const mpmc = open(path);
  onOneThread(mpmc);
  for (const [name, kind] of Object.entries(KINDS)) {
    const shares = await acrossWorkers(mpmc, path, kind);
    console.log(`${name}: ${PRODUCERS * PER_PRODUCER} elements across Workers: ${shares}`);
  }
  process.exit(0);
} else {
  const { path, address, role, id } = workerData as Task;
  const mpmc = open(path);
  const openEnd = role === 'produce' ? mpmc.mpmc_open_producer : mpmc.mpmc_open_consumer;
  const end = pointerFrom(mpmc, (out) => openEnd(address as Pointer, out));
  const received = role === 'produce' ? produce(mpmc, end, id) : consume(mpmc, end);
  mpmc.mpmc_destroy(end);
  parentPort?.postMessage(received);
}
