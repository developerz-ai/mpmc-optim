/** Jobs from the main thread to two Workers over one queue, without structured clones.
 *    bun jobs.ts <prefix>/lib/libmpmc.so
 *
 * A queue has an address, and every Worker of the process can use it. A typed array is an array of
 * elements, so one call moves many: cheaper than a foreign call for each. mpmc_pop_n blocks the Worker's
 * event loop while it waits: give waiting its own Worker, and use the try functions elsewhere. */
import { dlopen, FFIType, type Pointer } from 'bun:ffi';
import { isMainThread, parentPort, Worker, workerData } from 'node:worker_threads';

const OK = 0;
const library = process.argv[2] ?? 'libmpmc.so';
const mpmc = dlopen(library, {
  mpmc_create: { args: [FFIType.ptr, FFIType.ptr], returns: FFIType.i32 },
  mpmc_options_problem: { args: [FFIType.ptr], returns: FFIType.cstring },
  mpmc_push_n: { args: [FFIType.ptr, FFIType.ptr, FFIType.u64], returns: FFIType.i64_fast },
  mpmc_pop_n: { args: [FFIType.ptr, FFIType.ptr, FFIType.u64], returns: FFIType.i64_fast },
  mpmc_close: { args: [FFIType.ptr], returns: FFIType.i32 },
  mpmc_destroy: { args: [FFIType.ptr] },
}).symbols;

/** mpmc_options as bytes. What is left out is 0, and 0 is the default of every option. */
function createQueue(capacity: number, elementSize: number): Pointer {
  const options = new Uint8Array(32);
  const fields = new DataView(options.buffer);
  fields.setUint32(0, options.byteLength, true); // struct_size
  fields.setBigUint64(8, BigInt(capacity), true);
  fields.setUint32(16, elementSize, true);
  const queue = new BigUint64Array(1);
  if (mpmc.mpmc_create(options, queue) !== OK) {
    throw new Error(`mpmc_create: ${mpmc.mpmc_options_problem(options) ?? 'no memory'}`);
  }
  return Number(queue[0]) as Pointer;
}

if (isMainThread) {
  const queue = createQueue(64, 8);
  const totals = [1, 2].map(
    () =>
      new Promise<number>((resolve, reject) => {
        const worker = new Worker(new URL(import.meta.url), {
          argv: [library],
          workerData: queue,
        });
        worker.once('message', resolve);
        worker.once('error', reject);
      }),
  );
  const jobs = Float64Array.from({ length: 1000 }, (_, index) => index + 1);
  mpmc.mpmc_push_n(queue, jobs, jobs.length); // waits whenever the queue is full, until all are in
  mpmc.mpmc_close(queue);
  const [a = 0, b = 0] = await Promise.all(totals);
  mpmc.mpmc_destroy(queue);
  console.log(a + b);
} else {
  const queue = workerData as Pointer;
  const jobs = new Float64Array(16);
  let total = 0;
  for (;;) {
    const count = Number(mpmc.mpmc_pop_n(queue, jobs, jobs.length)); // waits for the first one only
    if (count < 0) break; // closed, and every job has been taken
    for (const job of jobs.subarray(0, count)) total += job;
  }
  parentPort?.postMessage(total);
}
