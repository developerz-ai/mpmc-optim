// Jobs from one goroutine, worked off by two others. With the static library, or with the shared one:
//
//	CGO_CFLAGS=-I<prefix>/include CGO_LDFLAGS=<prefix>/lib/libmpmc.a go run jobs.go
//	CGO_CFLAGS=-I<prefix>/include CGO_LDFLAGS='-L<prefix>/lib -lmpmc -Wl,-rpath,<prefix>/lib' go run jobs.go
//
// No test runs this. Both lines were run by hand with Go 1.27.5 on Linux x86-64, as of 2027-01.
//
// A goroutine that waits in mpmc_pop keeps an operating system thread. Go channels suit most Go
// programs better: this is for sharing a queue with C code.
package main

// #include <mpmc/mpmc.h>
import "C"

import (
	"fmt"
	"log"
	"unsafe"
)

// Without Go pointers: the garbage collector does not look into the queue.
type job struct {
	id     uint32
	amount float64
}

func main() {
	options := C.mpmc_options{
		struct_size:  C.uint32_t(C.sizeof_mpmc_options),
		capacity:     1024,
		element_size: C.uint32_t(unsafe.Sizeof(job{})),
	}
	var queue *C.mpmc_queue
	if status := C.mpmc_create(&options, &queue); status != C.MPMC_OK {
		log.Fatalf("mpmc_create: %s", C.GoString(C.mpmc_status_string(status)))
	}

	totals := make(chan float64)
	for range 2 {
		go func() {
			var next job
			total := 0.0
			for C.mpmc_pop(queue, unsafe.Pointer(&next)) == C.MPMC_OK {
				total += next.amount
			}
			totals <- total
		}()
	}

	for id := uint32(1); id <= 1000; id++ {
		next := job{id: id, amount: 0.5}
		C.mpmc_push(queue, unsafe.Pointer(&next))
	}
	C.mpmc_close(queue)

	total := <-totals + <-totals
	C.mpmc_destroy(queue) // both workers are done with it
	fmt.Printf("%.1f\n", total)
}
