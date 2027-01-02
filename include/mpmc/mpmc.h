/* mpmc: multi-producer multi-consumer FIFO queues of fixed-size elements, for C11 and for every
 * language that can call C.
 *
 *   mpmc_options options = MPMC_OPTIONS_INIT;
 *   options.capacity = 1024;
 *   options.element_size = sizeof(struct job);
 *   mpmc_queue* queue;
 *   if (mpmc_create(&options, &queue) != MPMC_OK) return 1;
 *
 *   mpmc_push(queue, &job);                               producers, any number of threads
 *   while (mpmc_pop(queue, &job) == MPMC_OK) run(&job);   consumers, any number of threads
 *
 *   mpmc_close(queue);     pushes now fail, pops drain what is left, then report MPMC_CLOSED
 *   mpmc_destroy(queue);   after every thread is done with the queue
 *
 * There are four kinds of queue: bounded, the default, lock-free, elastic and sharded. They share the
 * type, the functions and the answers. What differs is at MPMC_KIND_BOUNDED.
 *
 * True for every function, unless its comment says otherwise:
 *   Threads   Any thread may call it at any time. What a thread wrote before it pushed an element is
 *             visible to the thread that pops it, so a pointer can be handed over as it is.
 *   Order     First in, first out. Elements of one producer are popped in the order it pushed them.
 *             A sharded queue promises only the second part.
 *   Elements  Are element_size bytes, copied in and copied out. Element pointers need no alignment.
 *             For anything larger, or that owns something, queue a pointer or an index.
 *   Failure   Is the return value. errno keeps its value, nothing is printed, nothing is thrown. A
 *             push that fails has not queued the element; a pop that fails has not written *item.
 *   NULL      A NULL queue or element gives MPMC_INVALID, or 0 from the functions that only report
 *             a number.
 *   Nothing   An _n function that is asked for 0 elements returns 0 and looks at nothing else, unless
 *             the queue is NULL.
 *   Ends      Take the place of the queue in every function: mpmc_open_producer. A push on a consumer
 *             end and a pop on a producer end give MPMC_INVALID.
 *   Waiting   Ends with an element (or room for one), with mpmc_close or with the timeout. Signals
 *             do not end it. A waiting thread sleeps in the kernel, see MPMC_WAIT_SLEEP.
 *
 * Misuse with undefined behaviour:
 *   - Destroying a queue or an end while another thread is inside a call on it, waiting ones
 *     included, or using it afterwards.
 *   - Two threads at a time pushing or popping through one end.
 *   - Breaking the promise of MPMC_SINGLE_PRODUCER or MPMC_SINGLE_CONSUMER.
 *   - Using a queue in a forked child, except to destroy it. The child has a copy, not the queue,
 *     and an operation another thread had begun at the fork never ends there.
 *   - Calling from a signal handler.
 * Killing a thread inside a call (pthread_cancel, TerminateThread) can leave the queue stuck.
 *
 * ThreadSanitizer and MemorySanitizer report races and uninitialised values that are not there unless
 * the library was compiled with the same -fsanitize option: compile its source, not a prebuilt one.
 *
 * Compatibility. In all of 1.x nothing that this header declares changes: not a value, not a field,
 * not a signature. Later versions only add, and the library keeps its name, libmpmc.so.1. Three
 * numbers may grow: MPMC_ABI_VERSION, which counts the additions, and the limits
 * MPMC_ELEMENT_SIZE_MAX and MPMC_PARTS_MAX, which count as one. The rules for additions are at
 * mpmc_options and mpmc_status. */
#ifndef MPMC_MPMC_H
#define MPMC_MPMC_H

#include <stdint.h>

/* For a C++ caller: nothing is ever thrown. Nothing at all for C. */
#if defined(__cplusplus) && (__cplusplus >= 201103L || defined(_MSC_VER))
#define MPMC_NOEXCEPT noexcept
#else
#define MPMC_NOEXCEPT
#endif

/* MPMC_C_EXPORTS is defined only while the shared library itself is compiled. */
#if !defined(MPMC_C_EXPORTS)
#define MPMC_API
#elif defined(_WIN32)
#define MPMC_API __declspec(dllexport)
#else
#define MPMC_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Counts the additions to this header. A library has everything declared here when
 * mpmc_abi_version() >= MPMC_ABI_VERSION. Version 2, the first one of 1.x, added the kinds
 * other than bounded, the ends, mpmc_parts and the _n functions that wait. Version 3, in 1.2, added
 * mpmc_options_problem. */
#define MPMC_ABI_VERSION 3

typedef struct mpmc_queue mpmc_queue;

/* What a call reports: one of the values below. Later versions may add values, only for calls that
 * use something that is new too. */
typedef int32_t mpmc_status;

#define MPMC_OK 0
#define MPMC_FULL 1      /* no slot was free just now */
#define MPMC_EMPTY 2     /* no element was ready just now */
#define MPMC_CLOSED 3    /* push: refused. pop: closed and drained, no element will ever come */
#define MPMC_TIMEOUT 4   /* the time ran out first */
#define MPMC_INVALID 5   /* an argument is wrong: nothing happened */
#define MPMC_NO_MEMORY 6 /* mpmc_create, mpmc_open_*: the system refused, or it cannot exist */

/* The largest element_size and the largest parts. A later version may accept more, never less. */
#define MPMC_ELEMENT_SIZE_MAX 1024
#define MPMC_PARTS_MAX 4096

/* A timeout_ns that never runs out: (uint64_t)-1. */
#define MPMC_FOREVER 0xffffffffffffffffu

/* mpmc_options.flags: promises by the caller, any combination. The library may use them to be
 * faster. At most one thread at a time is inside a push function or mpmc_close, on the queue and all
 * its ends together. Another thread may take over after synchronising with the last one, by a join or
 * a mutex. MPMC_KIND_SHARDED takes neither flag: it is there for many threads. */
#define MPMC_SINGLE_PRODUCER 1u
/* The same promise for the pop functions. */
#define MPMC_SINGLE_CONSUMER 2u

/* mpmc_options.wait: how mpmc_push, mpmc_pop, their _n forms and their timed forms wait. */
#define MPMC_WAIT_SLEEP 0u /* spin for microseconds, then sleep in the kernel */
/* Never sleep: a waiting thread keeps its core busy. The other calls get faster, because they need
 * not look for sleepers: also the right choice for a queue that is only ever polled. */
#define MPMC_WAIT_SPIN 1u

/* mpmc_options.kind. Every kind waits, closes and reports in the same way. What differs:
 *
 * BOUNDED     One ring of `capacity` elements. A thread that stops inside a push or a pop, preempted
 *             or killed, holds up the other side at its element until it goes on: mutex-free, not
 *             lock-free.
 *
 * LOCK_FREE   The same queue on another ring: a thread that stops anywhere inside a push or a pop
 *             costs the others one slot of capacity, and they go on. Inside an _n function it can be
 *             as many slots as the elements it was asked for. Every call does more atomic operations
 *             for that. It covers what a call attempts, not the waiting: a sleeping thread
 *             depends on the one that wakes it, and pops say EMPTY rather than CLOSED until a push
 *             that was under way at mpmc_close has finished.
 *
 * ELASTIC     Rings of `capacity` elements, called segments: one while the consumers keep up, a chain
 *             of at most `parts` when they fall behind. First in, first out across all of them.
 *             A stopped thread costs what it costs in a bounded queue.
 *     Memory  mpmc_create takes the address space of all segments, and on Windows their commit
 *             charge: a refusal is its MPMC_NO_MEMORY, and no push ever allocates. With
 *             MPMC_MEMORY_LAZY a queue of 1 MiB or more pays for the pages of a segment when it is
 *             first used.
 *             They stay until mpmc_destroy: what the longest burst needed is not given back.
 *     FULL    No segment is free. A segment is used again once it is empty as a whole, so FULL can
 *             come from (parts - 1) * capacity + 1 elements on, and earlier while calls under way on
 *             other threads hold a segment.
 *     Bulk    One call of a _try_ function stays inside one segment: call again for the rest. So may
 *             mpmc_pop_n. mpmc_push_n goes on by itself.
 *
 * SHARDED     `parts` separate rings of `capacity` elements, called shards, so that many threads do
 *             not meet at one place. The price is the order.
 *     Ends    Every thread needs one, from mpmc_open_producer or mpmc_open_consumer. A push or a pop
 *             on the queue itself gives MPMC_INVALID.
 *     Order   Per producer end only. Between the elements of two ends there is none.
 *     Cover   A consumer end has a shard of its own and looks elsewhere only when that is empty. An
 *             element in a shard that is no popping end's own can therefore wait for ever, and so can
 *             a push once that shard is full. Open at least mpmc_parts consumer ends (in turn, they
 *             cover all shards) and keep every one of them popping. An end opened in place of a
 *             destroyed one takes the next shard in turn, which is rarely the old one's: hand the
 *             end itself to the thread that takes over.
 *     FULL    The shard of this producer end has no free slot. Others may be empty.
 *     EMPTY   Every shard was looked at once, and none had an element ready.
 *     Bulk    One mpmc_try_pop_n takes from one shard, however many have elements.
 *             A stopped thread holds up its shard only. */
#define MPMC_KIND_BOUNDED 0u
#define MPMC_KIND_LOCK_FREE 1u
#define MPMC_KIND_ELASTIC 2u
#define MPMC_KIND_SHARDED 3u

/* mpmc_options.memory: when the queue's memory is committed. */
#define MPMC_MEMORY_LAZY 0u /* from 1 MiB on: at first use, page by page, where the system can */
#define MPMC_MEMORY_PREFAULT 1u /* inside mpmc_create: no push or pop takes a page fault */
/* PREFAULT on 2 MiB pages where the system grants them. The smallest queue then costs 2 MiB. Both
 * commit every segment of an elastic queue. */
#define MPMC_MEMORY_HUGE 2u

/* What to create. Start from MPMC_OPTIONS_INIT, or from zeroed bytes plus struct_size.
 *
 * Later versions append fields, and 0 in a new field means what happened before it existed. A caller
 * with the older, shorter struct is thus served as before. A caller with a longer struct than the
 * library knows is served if the unknown bytes are 0. Unknown flags, unknown values and unknown
 * bytes that are not 0 give MPMC_INVALID: a request is never silently ignored. */
typedef struct mpmc_options {
  uint32_t struct_size;  /* sizeof(mpmc_options) of the caller */
  uint32_t flags;        /* MPMC_SINGLE_* or 0 */
  uint64_t capacity;     /* elements, at least 1, of each part. It may hold more: mpmc_capacity */
  uint32_t element_size; /* bytes, 1 to MPMC_ELEMENT_SIZE_MAX */
  uint32_t wait;         /* MPMC_WAIT_* */
  uint32_t memory;       /* MPMC_MEMORY_* */
  uint32_t reserved;     /* 0 */
  /* Since version 2: */
  uint32_t kind; /* MPMC_KIND_* */
  /* ELASTIC: the most segments, 1 to MPMC_PARTS_MAX. There is no default: it bounds the memory.
   * SHARDED: the shards, 1 to MPMC_PARTS_MAX. Or 0, and the library picks: one per group of CPUs that
   * share a last-level cache, counting only CPUs the calling thread may run on, and not more than the
   * cgroup's CPU quota pays for, nor than 64. 1 where the system does not say, today everywhere but on
   * Linux. Ask mpmc_parts for the number: it is also how many consumer ends the queue needs.
   * Other kinds: 0. */
  uint32_t parts;
} mpmc_options;

#define MPMC_OPTIONS_INIT {sizeof(mpmc_options), 0, 0, 0, 0, 0, 0, 0, 0}

/* Creates a queue in *queue. OK, INVALID or NO_MEMORY; on failure *queue is NULL, and
 * mpmc_options_problem says what is INVALID. An element costs its size rounded up to a power of two,
 * at least 8, plus 8 bytes unless both MPMC_SINGLE_* flags are set: 24 bytes for 12, or 16 with both.
 * The other kinds round up to 8, 32, 128 or 1024, plus 40 bytes if lock-free, plus 8 and about 1 KiB
 * per part if elastic or sharded. That is not a promise. */
MPMC_API mpmc_status mpmc_create(const mpmc_options* options, mpmc_queue** queue) MPMC_NOEXCEPT;

/* Why mpmc_create says INVALID to these options: one English sentence about the first field that is
 * wrong, with what it may be. NULL if it does not, and then it can still say NO_MEMORY. The text is for
 * people and may change in any release. Static storage. Since version 3. */
MPMC_API const char* mpmc_options_problem(const mpmc_options* options) MPMC_NOEXCEPT;

/* Frees the queue and the bytes still in it, or one end. No other thread may be inside a call on it
 * or make one later: close, join the threads, then destroy. Receiving an element does not mean that
 * the push that sent it has returned. NULL is fine.
 * A queue with open ends lives on in them, and goes with the last of them. */
MPMC_API void mpmc_destroy(mpmc_queue* queue) MPMC_NOEXCEPT;

/* Opens an end: access to the queue for one thread and one direction. A sharded queue is used through
 * ends only. The other kinds have them too, so that code can serve every kind without asking.
 *   Use       An end takes the place of the queue in every function. mpmc_close closes the queue, not
 *             the end, and mpmc_capacity and the like report on the queue. `queue` may be an end here
 *             too: the new one belongs to the same queue.
 *   Threads   One thread at a time pushes or pops through an end. Another may take over after
 *             synchronising with it, by a join or a mutex. The other functions are for any thread.
 *   Lifetime  mpmc_destroy frees the end and closes nothing. The queue and its ends may be destroyed
 *             in any order: the memory goes with the last of them, so an end that is never destroyed
 *             is a leak of the whole queue.
 *   Shards    The producer ends take the shards in turn, each one shard for good. So do the consumer
 *             ends, but they take from the other shards too when their own is empty. A sharded queue
 *             needs mpmc_parts of them, all popping: MPMC_KIND_BOUNDED says why.
 * Any thread, at any time, on a closed queue too. OK, INVALID or NO_MEMORY; on failure *end is
 * NULL. */
MPMC_API mpmc_status mpmc_open_producer(mpmc_queue* queue, mpmc_queue** end) MPMC_NOEXCEPT;
MPMC_API mpmc_status mpmc_open_consumer(mpmc_queue* queue, mpmc_queue** end) MPMC_NOEXCEPT;

/* Copies *item in. OK, FULL, CLOSED or INVALID. Never waits. FULL can come while size_approx is
 * below capacity: a pop that has not finished still holds its slot. */
MPMC_API mpmc_status mpmc_try_push(mpmc_queue* queue, const void* item) MPMC_NOEXCEPT;

/* Moves the oldest element to *item. OK, EMPTY, CLOSED or INVALID. Never waits. EMPTY can come while
 * size_approx is above 0: a push that has not finished still holds its slot. */
MPMC_API mpmc_status mpmc_try_pop(mpmc_queue* queue, void* item) MPMC_NOEXCEPT;

/* Like mpmc_try_push, but waits for room. OK, CLOSED or INVALID. */
MPMC_API mpmc_status mpmc_push(mpmc_queue* queue, const void* item) MPMC_NOEXCEPT;

/* Like mpmc_try_pop, but waits for an element. OK, CLOSED or INVALID. */
MPMC_API mpmc_status mpmc_pop(mpmc_queue* queue, void* item) MPMC_NOEXCEPT;

/* mpmc_push for at most timeout_ns nanoseconds of monotonic time: TIMEOUT after that, never FULL.
 * 0 tries without waiting; MPMC_FOREVER is mpmc_push. */
MPMC_API mpmc_status mpmc_push_for(mpmc_queue* queue, const void* item,
                                   uint64_t timeout_ns) MPMC_NOEXCEPT;

/* mpmc_pop for at most timeout_ns nanoseconds of monotonic time: TIMEOUT after that, never EMPTY.
 * 0 tries without waiting; MPMC_FOREVER is mpmc_pop. */
MPMC_API mpmc_status mpmc_pop_for(mpmc_queue* queue, void* item, uint64_t timeout_ns) MPMC_NOEXCEPT;

/* Pushes the first elements of the array `items`, up to `count`, in order, cheaper than one by one.
 * Returns how many, or a negated status if none: -MPMC_FULL, -MPMC_CLOSED or -MPMC_INVALID. 0 only
 * for count 0. Fewer than `count` is normal. Never waits. Other producers' elements may land in
 * between. */
MPMC_API int64_t mpmc_try_push_n(mpmc_queue* queue, const void* items,
                                 uint64_t count) MPMC_NOEXCEPT;

/* Pops up to `count` elements into the array `items`, oldest first. Returns how many, or a negated
 * status if none: -MPMC_EMPTY, -MPMC_CLOSED or -MPMC_INVALID. 0 only for count 0. Never waits. */
MPMC_API int64_t mpmc_try_pop_n(mpmc_queue* queue, void* items, uint64_t count) MPMC_NOEXCEPT;

/* Pushes all `count` elements, in order, and waits for room as often as it takes. Returns how many
 * went in. Fewer than `count` only once the queue is closed: consumers still get what went in, and
 * the next call says -MPMC_CLOSED. Or a negated status if none did: -MPMC_CLOSED or -MPMC_INVALID. 0
 * only for count 0. Other producers' elements may land in between. */
MPMC_API int64_t mpmc_push_n(mpmc_queue* queue, const void* items, uint64_t count) MPMC_NOEXCEPT;

/* Waits for one element, then takes what else is there, up to `count`, oldest first. Returns how many,
 * or a negated status if none: -MPMC_CLOSED or -MPMC_INVALID. 0 only for count 0. Fewer than `count`
 * is normal: it never waits for a second element. */
MPMC_API int64_t mpmc_pop_n(mpmc_queue* queue, void* items, uint64_t count) MPMC_NOEXCEPT;

/* The same for at most timeout_ns nanoseconds of monotonic time. For a push they begin when its first
 * run of elements is in. Time up with nothing moved is -MPMC_TIMEOUT, never -MPMC_FULL or -MPMC_EMPTY.
 * Time up during a push returns how many went in: call again with the rest. That can happen with room
 * left, as a long batch takes time of its own. 0 is one mpmc_try_push_n or mpmc_try_pop_n;
 * MPMC_FOREVER never runs out. */
MPMC_API int64_t mpmc_push_n_for(mpmc_queue* queue, const void* items, uint64_t count,
                                 uint64_t timeout_ns) MPMC_NOEXCEPT;
MPMC_API int64_t mpmc_pop_n_for(mpmc_queue* queue, void* items, uint64_t count,
                                uint64_t timeout_ns) MPMC_NOEXCEPT;

/* Refuses every later push and wakes every waiting thread. Pops drain what is left, then report
 * CLOSED. OK also when it was closed before; INVALID. With MPMC_SINGLE_PRODUCER it is a call of the
 * producer. */
MPMC_API mpmc_status mpmc_close(mpmc_queue* queue) MPMC_NOEXCEPT;

/* 1 after mpmc_close, else 0. A closed queue can still hold elements: pop until CLOSED. While another
 * thread is inside mpmc_close, a push on a sharded queue can say CLOSED shortly before this says 1. */
MPMC_API int32_t mpmc_is_closed(const mpmc_queue* queue) MPMC_NOEXCEPT;

/* The most elements the queue can hold: options.capacity or more, today the next power of two, times
 * mpmc_parts. An elastic queue can be full before that, and a producer of a sharded queue fills its
 * own shard only: MPMC_KIND_BOUNDED. */
MPMC_API uint64_t mpmc_capacity(const mpmc_queue* queue) MPMC_NOEXCEPT;

/* The most segments of an elastic queue; the shards of a sharded one, also when options.parts was 0.
 * 1 for the other kinds. */
MPMC_API uint32_t mpmc_parts(const mpmc_queue* queue) MPMC_NOEXCEPT;

/* Between 0 and the capacity, and out of date on return: for monitoring, not for decisions. */
MPMC_API uint64_t mpmc_size_approx(const mpmc_queue* queue) MPMC_NOEXCEPT;

/* options.element_size. */
MPMC_API uint32_t mpmc_element_size(const mpmc_queue* queue) MPMC_NOEXCEPT;

/* "ok", "full", ...; "unknown" for any other value. A negated status, as the _n functions return it,
 * has the same text. Static storage, never NULL. */
MPMC_API const char* mpmc_status_string(mpmc_status status) MPMC_NOEXCEPT;

/* The version of the library that runs, "1.2.3". Static storage. */
MPMC_API const char* mpmc_version(void) MPMC_NOEXCEPT;

/* The MPMC_ABI_VERSION the library was built with. */
MPMC_API uint32_t mpmc_abi_version(void) MPMC_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif
