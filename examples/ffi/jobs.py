"""Jobs from one thread, worked off by two others: python3 jobs.py <prefix>/lib/libmpmc.so

ctypes.CDLL releases the interpreter lock during a call, so a thread that waits in mpmc_pop does not
stop the others. Ctrl-C does not end such a wait: use mpmc_pop_for in a loop where that matters.
"""

import ctypes
import sys
import threading

OK = 0


class Options(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("flags", ctypes.c_uint32),
        ("capacity", ctypes.c_uint64),
        ("element_size", ctypes.c_uint32),
        ("wait", ctypes.c_uint32),
        ("memory", ctypes.c_uint32),
        ("reserved", ctypes.c_uint32),
    ]


class Job(ctypes.Structure):
    _fields_ = [("id", ctypes.c_uint32), ("amount", ctypes.c_double)]


mpmc = ctypes.CDLL(sys.argv[1] if len(sys.argv) > 1 else "libmpmc.so")
# Without these ctypes passes pointers as 32-bit integers.
mpmc.mpmc_create.argtypes = [ctypes.POINTER(Options), ctypes.POINTER(ctypes.c_void_p)]
mpmc.mpmc_push.argtypes = mpmc.mpmc_pop.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
mpmc.mpmc_close.argtypes = mpmc.mpmc_destroy.argtypes = [ctypes.c_void_p]
mpmc.mpmc_destroy.restype = None

options = Options(
    struct_size=ctypes.sizeof(Options), capacity=1024, element_size=ctypes.sizeof(Job)
)
queue = ctypes.c_void_p()
status = mpmc.mpmc_create(ctypes.byref(options), ctypes.byref(queue))
if status != OK:
    sys.exit(f"mpmc_create: status {status}")

totals = [0.0, 0.0]


def work(worker):
    job = Job()
    while mpmc.mpmc_pop(queue, ctypes.byref(job)) == OK:
        totals[worker] += job.amount


workers = [threading.Thread(target=work, args=(n,)) for n in range(2)]
for thread in workers:
    thread.start()
for number in range(1, 1001):
    mpmc.mpmc_push(queue, ctypes.byref(Job(number, 0.5)))
mpmc.mpmc_close(queue)
for thread in workers:
    thread.join()
mpmc.mpmc_destroy(queue)
print(sum(totals))
