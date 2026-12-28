/** Jobs from the main thread to two Workers over one queue, without structured clones.
 *    bun jobs.ts <prefix>/lib/libmpmc.so
 *
 * A queue has an address, and every Worker of the process can use it. mpmc_pop blocks the Worker's
 * event loop while it waits: give waiting its own Worker, and use the try functions elsewhere. */
import { dlopen, FFIType, type Pointer } from 'bun:ffi';
import { isMainThread, parentPort, Worker, workerData } from 'node:worker_threads';

const OK = 0;
const library = process.argv[2] ?? 'libmpmc.so';
const mpmc = dlopen(library, {
  mpmc_create: { args: [FFIType.ptr, FFIType.ptr], returns: FFIType.i32 },
  mpmc_push: { args: [FFIType.ptr, FFIType.ptr], returns: FFIType.i32 },
  mpmc_pop: { args: [FFIType.ptr, FFIType.ptr], returns: FFIType.i32 },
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
  const status = mpmc.mpmc_create(options, queue);
  if (status !== OK) throw new Error(`mpmc_create: status ${status}`);
  return Number(queue[0]) as Pointer;
}

if (isMainThread) {
  const queue = createQueue(1024, 8);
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
  const job = new Float64Array(1); // one buffer for every push: the queue copies the element
  for (let id = 1; id <= 1000; id++) {
    job[0] = id;
    mpmc.mpmc_push(queue, job);
  }
  mpmc.mpmc_close(queue);
  const [a = 0, b = 0] = await Promise.all(totals);
  mpmc.mpmc_destroy(queue);
  console.log(a + b);
} else {
  const queue = workerData as Pointer;
  const job = new Float64Array(1);
  let total = 0;
  while (mpmc.mpmc_pop(queue, job) === OK) total += job[0] ?? 0;
  parentPort?.postMessage(total);
}
