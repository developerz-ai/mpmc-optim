"""The C interface through ctypes: python3 python_test.py <shared library>.

ctypes.CDLL releases the interpreter lock around each call, so threads wait in mpmc_pop while
others run.
"""

import ctypes
import sys
import threading
from ctypes import POINTER, byref, c_char_p, c_int32, c_int64, c_uint32, c_uint64, c_void_p

OK, FULL, EMPTY, CLOSED, TIMEOUT, INVALID, NO_MEMORY = range(7)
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
    ]


class Message(ctypes.Structure):
    _fields_ = [("producer", c_uint32), ("sequence", c_uint32), ("check", c_uint64)]


SIGNATURES = {
    "mpmc_create": (c_int32, [POINTER(Options), POINTER(c_void_p)]),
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
    "mpmc_capacity": (c_uint64, [c_void_p]),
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


def create(mpmc, capacity, element_size):
    options = Options(
        struct_size=ctypes.sizeof(Options), capacity=capacity, element_size=element_size
    )
    queue = c_void_p()
    status = mpmc.mpmc_create(byref(options), byref(queue))
    check(status == OK, mpmc.mpmc_status_string(status))
    return queue


def on_one_thread(mpmc):
    check(ctypes.sizeof(Options) == 32, "layout of mpmc_options")
    check(mpmc.mpmc_abi_version() >= 1, "abi version")
    queue = create(mpmc, 5, 3)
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


def across_threads(mpmc):
    queue = create(mpmc, 16, ctypes.sizeof(Message))
    received = [[] for _ in range(CONSUMERS)]
    failures = []

    def produce(producer):
        for sequence in range(PER_PRODUCER):
            message = Message(producer, sequence, producer * 1_000_003 + sequence)
            check(mpmc.mpmc_push(queue, byref(message)) == OK, "push")

    def consume(consumer):
        message = Message()
        while (status := mpmc.mpmc_pop(queue, byref(message))) == OK:
            expected = message.producer * 1_000_003 + message.sequence
            check(message.check == expected, "torn message")
            received[consumer].append((message.producer, message.sequence))
        check(status == CLOSED, "pop")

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


if __name__ == "__main__":
    library = load(sys.argv[1])
    on_one_thread(library)
    across_threads(library)
    print(f"{PRODUCERS * PER_PRODUCER} messages across threads")
