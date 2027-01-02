"""Jobs from one thread, worked off by two others: python3 jobs.py <prefix>/lib/libmpmc.so

Needs libmpmc 1.2. ctypes.CDLL releases the interpreter lock during a call, so a thread that waits in
the queue does not stop the others. Ctrl-C does not end such a wait: pass a timeout, in a loop if need
be, wherever somebody may want to stop the program.
"""

import ctypes
import sys
import threading
from ctypes import POINTER, byref, c_char_p, c_int32, c_int64, c_uint32, c_uint64, c_void_p

OK, FULL, EMPTY, CLOSED, TIMEOUT, INVALID, NO_MEMORY = range(7)
ABI_VERSION = 3
FOREVER = 2**64 - 1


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


# Without these ctypes passes pointers as 32-bit integers.
SIGNATURES = {
    "mpmc_create": (c_int32, [POINTER(Options), POINTER(c_void_p)]),
    "mpmc_options_problem": (c_char_p, [POINTER(Options)]),
    "mpmc_destroy": (None, [c_void_p]),
    "mpmc_push_n_for": (c_int64, [c_void_p, c_void_p, c_uint64, c_uint64]),
    "mpmc_pop_n_for": (c_int64, [c_void_p, c_void_p, c_uint64, c_uint64]),
    "mpmc_close": (c_int32, [c_void_p]),
    "mpmc_status_string": (c_char_p, [c_int32]),
}


class Closed(Exception):
    """push: refused. pop: closed, and nothing is left."""


def load(path):
    library = ctypes.CDLL(path)
    if library.mpmc_abi_version() < ABI_VERSION:
        raise ImportError(f"{path} is older than libmpmc 1.2")
    for name, (result, arguments) in SIGNATURES.items():
        function = getattr(library, name)
        function.restype, function.argtypes = result, arguments
    return library


def nanoseconds(timeout):
    return FOREVER if timeout is None else int(min(max(timeout, 0) * 1e9, FOREVER))


class Queue:
    """A bounded queue of one ctypes type, copied in and out, for any number of threads.

    Plain values only, no c_char_p, py_object or pointer: what those point to is not kept alive.

    A timeout is in seconds, and None waits for ever. TimeoutError: nothing was pushed or popped.
    """

    def __init__(self, library, element, capacity):
        self._library, self._element, self._queue = library, element, c_void_p()
        size = ctypes.sizeof(Options)
        options = Options(size, capacity=capacity, element_size=ctypes.sizeof(element))
        if library.mpmc_create(byref(options), byref(self._queue)) != OK:
            problem = library.mpmc_options_problem(byref(options))
            raise ValueError(problem.decode()) if problem else MemoryError(f"{capacity} elements")

    def push(self, items, timeout=None):
        """Waits until all are in. Returns how many are: fewer if the time ran out or it was closed."""
        array = (self._element * len(items))(*items)
        return self._count(self._library.mpmc_push_n_for, array, timeout)

    def pop(self, most, timeout=None):
        """Waits for one element, then takes what else is there, up to `most`."""
        array = (self._element * most)()
        return array[: self._count(self._library.mpmc_pop_n_for, array, timeout)]

    def close(self):
        """Pushes now raise Closed, and so do pops once the queue is empty."""
        self._library.mpmc_close(self._queue)

    def destroy(self):
        """Only after every thread is done with the queue."""
        self._library.mpmc_destroy(self._queue)
        self._queue = None  # NULL, which every call refuses

    def _count(self, function, array, timeout):
        count = function(self._queue, array, len(array), nanoseconds(timeout))
        if count >= 0:
            return count
        if count == -CLOSED:
            raise Closed
        if count == -TIMEOUT:
            raise TimeoutError
        raise ValueError(self._library.mpmc_status_string(count).decode())


class Job(ctypes.Structure):
    _fields_ = [("id", c_uint32), ("amount", ctypes.c_double)]


def main(path):
    queue = Queue(load(path), Job, 64)
    totals = [0.0, 0.0]

    def work(worker):
        while True:
            try:
                totals[worker] += sum(job.amount for job in queue.pop(32, timeout=0.1))
            except TimeoutError:
                continue  # the place for other work, and for a look at a flag that says stop
            except Closed:
                return

    workers = [threading.Thread(target=work, args=(n,)) for n in range(2)]
    for thread in workers:
        thread.start()
    for first in range(0, 1000, 50):
        queue.push([Job(first + i, 0.5) for i in range(50)])
    queue.close()
    for thread in workers:
        thread.join()
    queue.destroy()
    print(sum(totals))


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "libmpmc.so")
