export type Workload =
  | 'throughput'
  | 'latency'
  | 'burst'
  | 'ping-pong'
  | 'empty-poll'
  | 'full-push'
  | 'uncontended'
  | 'cold';

/** One value on every axis. `load` is the share of saturation an open loop runs at. */
export type Cell = {
  readonly workload: Workload;
  readonly producers: number;
  readonly consumers: number;
  readonly payload: 8 | 64 | 256;
  readonly capacity: number;
  readonly batch: number;
  readonly wait: 'poll' | 'spin' | 'block';
  readonly memory: 'heap' | 'lazy' | 'prefault' | 'huge';
  readonly load?: number;
};

/** What a benchmark binary says about one of its queues. */
export type Subject = {
  readonly name: string;
  readonly source: string;
  readonly contract: string;
  readonly settings: string;
  readonly single_producer: boolean;
  readonly single_consumer: boolean;
  readonly native_batch: boolean;
  readonly takes_allocator: boolean;
  readonly waits: readonly Cell['wait'][];
};

export type Role = 'mpmc' | 'mpsc' | 'spmc' | 'spsc';

export const isOpenLoop = (cell: Cell) => cell.workload === 'latency' || cell.workload === 'burst';

export function threadCount(cell: Cell): number {
  switch (cell.workload) {
    case 'uncontended':
    case 'cold':
      return 1;
    case 'empty-poll':
      return cell.consumers;
    case 'full-push':
      return cell.producers;
    default:
      return cell.producers + cell.consumers;
  }
}

export function cellName(cell: Cell): string {
  const load = cell.load === undefined ? [] : [`load ${Math.round(cell.load * 100)}%`];
  return [
    cell.workload,
    `${cell.producers}x${cell.consumers}`,
    `${cell.payload} B`,
    `capacity ${cell.capacity}`,
    `batch ${cell.batch}`,
    cell.wait,
    cell.memory,
    ...load,
  ].join(', ');
}

export function roleOf(subject: Subject): Role {
  if (subject.single_producer) return subject.single_consumer ? 'spsc' : 'spmc';
  return subject.single_consumer ? 'mpsc' : 'mpmc';
}

/** A restricted queue runs only where its restriction is the reason to pick it. */
export function canRun(subject: Subject, cell: Cell): boolean {
  if (!subject.waits.includes(cell.wait)) return false;
  if (cell.memory !== 'heap' && !subject.takes_allocator) return false;
  switch (roleOf(subject)) {
    case 'mpmc':
      return true;
    case 'spsc':
      return cell.producers === 1 && cell.consumers === 1;
    case 'mpsc':
      return cell.producers > 1 && cell.consumers === 1;
    case 'spmc':
      return cell.producers === 1 && cell.consumers > 1;
  }
}
