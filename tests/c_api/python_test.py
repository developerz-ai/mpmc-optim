"""The C interface through ctypes: python3 python_test.py <shared library>. First with the calls as
they are, then through the class in examples/ffi/jobs.py.

ctypes.CDLL releases the interpreter lock around each call, so threads wait in mpmc_pop while
others run.
"""

import ctypes
import sys
import threading
from ctypes import POINTER, byref, c_char_p, c_int32, c_int64, c_uint32, c_uint64, c_void_p
from pathlib import Path

sys.dont_write_bytecode = True  # of a module in the source tree
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples" / "ffi"))
import jobs  # noqa: E402

OK, FULL, EMPTY, CLOSED, TIMEOUT, INVALID, NO_MEMORY = range(7)
BOUNDED, LOCK_FREE, ELASTIC, SHARDED = KINDS = range(4)
FOREVER = 2**64 - 1
PER_PRODUCER = 5000
PRODUCERS = CONSUMERS = 3


class Options(ctypes.Structure):
    _fields_ = [
        ("struct_size", c_uint32),
        ("flags", c_uint32),
        ("capacity", c_uint64),
        ("element_size", c_uint32),
        ("wait", c_uint32),
        ("memory", c_uint32),
        ("reserved", c_uint32),
        ("kind", c_uint32),
        ("parts", c_uint32),
    ]


VERSION_1_SIZE = 32


class Message(ctypes.Structure):
    _fields_ = [("producer", c_uint32), ("sequence", c_uint32), ("check", c_uint64)]


SIGNATURES = {
    "mpmc_create": (c_int32, [POINTER(Options), POINTER(c_void_p)]),
    "mpmc_options_problem": (c_char_p, [POINTER(Options)]),
    "mpmc_destroy": (None, [c_void_p]),
    "mpmc_try_push": (c_int32, [c_void_p, c_void_p]),
    "mpmc_try_pop": (c_int32, [c_void_p, c_void_p]),
    "mpmc_push": (c_int32, [c_void_p, c_void_p]),
    "mpmc_pop": (c_int32, [c_void_p, c_void_p]),
    "mpmc_push_for": (c_int32, [c_void_p, c_void_p, c_uint64]),
    "mpmc_pop_for": (c_int32, [c_void_p, c_void_p, c_uint64]),
    "mpmc_try_push_n": (c_int64, [c_void_p, c_void_p, c_uint64]),
    "mpmc_try_pop_n": (c_int64, [c_void_p, c_void_p, c_uint64]),
    "mpmc_close": (c_int32, [c_void_p]),
    "mpmc_is_closed": (c_int32, [c_void_p]),
    "mpmc_open_producer": (c_int32, [c_void_p, POINTER(c_void_p)]),
    "mpmc_open_consumer": (c_int32, [c_void_p, POINTER(c_void_p)]),
    "mpmc_capacity": (c_uint64, [c_void_p]),
    "mpmc_parts": (c_uint32, [c_void_p]),
    "mpmc_status_string": (c_char_p, [c_int32]),
    "mpmc_abi_version": (c_uint32, []),
}


def load(path):
    library = ctypes.CDLL(path)
    for name, (result, arguments) in SIGNATURES.items():
        function = getattr(library, name)
        function.restype = result
        function.argtypes = arguments
    return library


def check(condition, what):
    if not condition:
        raise AssertionError(what)


def create(mpmc, capacity, element_size, size=ctypes.sizeof(Options), **more):
    options = Options(struct_size=size, capacity=capacity, element_size=element_size, **more)
    queue = c_void_p()
    status = mpmc.mpmc_create(byref(options), byref(queue))
    check(status == OK, mpmc.mpmc_options_problem(byref(options)) or "no memory")
    return queue


def open_end(function, queue):
    end = c_void_p()
    check(function(queue, byref(end)) == OK, "open")
    return end


def on_one_thread(mpmc):
    check(ctypes.sizeof(Options) == 40, "layout of mpmc_options")
    check(mpmc.mpmc_abi_version() >= 3, "abi version")
    queue = create(mpmc, 5, 3, size=VERSION_1_SIZE)
    check(mpmc.mpmc_capacity(queue) == 8, "capacity")
    items = bytes(range(18))
    check(mpmc.mpmc_try_push_n(queue, items, 6) == 6, "push_n")
    out = ctypes.create_string_buffer(18)
    check(mpmc.mpmc_try_pop_n(queue, out, 6) == 6, "pop_n")
    check(out.raw == items, "bytes")
    check(mpmc.mpmc_pop_for(queue, out, 1000) == TIMEOUT, "timeout")
    check(mpmc.mpmc_try_pop(None, out) == INVALID, "None is NULL")
    mpmc.mpmc_close(queue)
    check(mpmc.mpmc_pop_for(queue, out, FOREVER) == CLOSED, "closed")
    check(mpmc.mpmc_try_push_n(queue, items, 6) == -CLOSED, "negated status")
    mpmc.mpmc_destroy(queue)

    sharded = create(mpmc, 5, 3, kind=SHARDED)
    parts = mpmc.mpmc_parts(sharded)
    check(1 <= parts <= 64 and mpmc.mpmc_capacity(sharded) == 8 * parts, "the library's choice")
    check(mpmc.mpmc_try_push(sharded, items) == INVALID, "a sharded queue is used through ends")
    mpmc.mpmc_destroy(sharded)


def across_threads(mpmc, kind):
    parts = 3 if kind in (ELASTIC, SHARDED) else 0
    queue = create(mpmc, 16, ctypes.sizeof(Message), kind=kind, parts=parts)
    received = [[] for _ in range(CONSUMERS)]
    failures = []

    def produce(producer):
        end = open_end(mpmc.mpmc_open_producer, queue)
        for sequence in range(PER_PRODUCER):
            message = Message(producer, sequence, producer * 1_000_003 + sequence)
            check(mpmc.mpmc_push(end, byref(message)) == OK, "push")
        mpmc.mpmc_destroy(end)

    def consume(consumer):
        end = open_end(mpmc.mpmc_open_consumer, queue)
        message = Message()
        while (status := mpmc.mpmc_pop(end, byref(message))) == OK:
            expected = message.producer * 1_000_003 + message.sequence
            check(message.check == expected, "torn message")
            received[consumer].append((message.producer, message.sequence))
        check(status == CLOSED, "pop")
        mpmc.mpmc_destroy(end)

    def start(body, number):
        def guarded():
            try:
                body(number)
            except AssertionError as failure:
                failures.append(failure)

        thread = threading.Thread(target=guarded)
        thread.start()
        return thread

    consumers = [start(consume, n) for n in range(CONSUMERS)]
    producers = [start(produce, n) for n in range(PRODUCERS)]
    for thread in producers:
        thread.join()
    mpmc.mpmc_close(queue)
    for thread in consumers:
        thread.join()
    mpmc.mpmc_destroy(queue)
    check(not failures, failures)

    for messages in received:
        for producer in range(PRODUCERS):
            own = [sequence for p, sequence in messages if p == producer]
            check(own == sorted(own), "producer order")
    everything = sorted(message for messages in received for message in messages)
    check(everything == [(p, s) for p in range(PRODUCERS) for s in range(PER_PRODUCER)], "loss")


def refusal(call, *arguments, **more):
    """What `call` raises."""
    try:
        call(*arguments, **more)
    except Exception as error:
        return error
    raise AssertionError(f"{call.__name__}{arguments} was accepted")


def the_example(path):
    library = jobs.load(path)
    error = refusal(jobs.Queue, library, jobs.Job, 0)
    check(type(error) is ValueError and "capacity must" in str(error), repr(error))
    check(type(refusal(jobs.Queue, library, jobs.Job, 2**62)) is MemoryError, "2**62 elements")

    queue = jobs.Queue(library, c_uint32, 4)
    check(type(refusal(queue.pop, 1, timeout=0.001)) is TimeoutError, "pop from an empty queue")
    check(queue.push(range(6), timeout=0.001) == 4, "a push that runs out of time says how many")
    check(type(refusal(queue.push, [6], timeout=0)) is TimeoutError, "push to a full queue")
    check(queue.pop(3) == [0, 1, 2] and queue.pop(3, timeout=float("inf")) == [3], "batches")
    check(type(refusal(queue.push, ["7"])) is TypeError, "an element of another type")
    queue.push([8])
    queue.close()
    check(type(refusal(queue.push, [9])) is jobs.Closed, "push to a closed queue")
    check(queue.pop(3) == [8], "what was left")
    check(type(refusal(queue.pop, 3)) is jobs.Closed, "pop from a closed and empty queue")
    queue.destroy()
    check(type(refusal(queue.pop, 3)) is ValueError, "pop after destroy")


if __name__ == "__main__":
    library = load(sys.argv[1])
    on_one_thread(library)
    for kind in KINDS:
        across_threads(library, kind)
    the_example(sys.argv[1])
    print(f"{PRODUCERS * PER_PRODUCER} messages across threads, on each of {len(KINDS)} kinds")
