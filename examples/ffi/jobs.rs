//! Jobs from one thread, worked off by two others.
//!   rustc --edition 2021 jobs.rs -L <prefix>/lib -l static=mpmc
//! macOS, whose linker takes the shared library beside the archive when asked by name:
//!   rustc --edition 2021 jobs.rs -C link-arg=<prefix>/lib/libmpmc.a

use std::ffi::c_void;
use std::mem::{size_of, MaybeUninit};
use std::ptr;

#[repr(C)]
#[derive(Default)]
struct Options {
    struct_size: u32,
    flags: u32,
    capacity: u64,
    element_size: u32,
    wait: u32,
    memory: u32,
    reserved: u32,
}

const OK: i32 = 0;

extern "C" {
    fn mpmc_create(options: *const Options, queue: *mut *mut c_void) -> i32;
    fn mpmc_destroy(queue: *mut c_void);
    fn mpmc_push(queue: *mut c_void, item: *const c_void) -> i32;
    fn mpmc_pop(queue: *mut c_void, item: *mut c_void) -> i32;
    fn mpmc_close(queue: *mut c_void) -> i32;
}

/// Elements are copied as bytes and dropped by nobody, hence `Copy`.
struct Queue<T: Copy + Send> {
    raw: *mut c_void,
    element: std::marker::PhantomData<T>,
}

// SAFETY: every function but mpmc_destroy may be called from any thread, and T may change threads.
unsafe impl<T: Copy + Send> Send for Queue<T> {}
unsafe impl<T: Copy + Send> Sync for Queue<T> {}

impl<T: Copy + Send> Queue<T> {
    fn new(capacity: u64) -> Result<Self, i32> {
        let options = Options {
            struct_size: size_of::<Options>() as u32,
            capacity,
            element_size: size_of::<T>() as u32,
            ..Options::default()
        };
        let mut raw = ptr::null_mut();
        match unsafe { mpmc_create(&options, &mut raw) } {
            OK => Ok(Queue {
                raw,
                element: std::marker::PhantomData,
            }),
            status => Err(status),
        }
    }

    /// False once the queue is closed.
    fn push(&self, item: T) -> bool {
        unsafe { mpmc_push(self.raw, ptr::from_ref(&item).cast()) == OK }
    }

    /// None once the queue is closed and drained.
    fn pop(&self) -> Option<T> {
        let mut item = MaybeUninit::<T>::uninit();
        // SAFETY: OK means that a whole element, once a T, has been copied into `item`.
        unsafe { (mpmc_pop(self.raw, item.as_mut_ptr().cast()) == OK).then(|| item.assume_init()) }
    }

    fn close(&self) {
        unsafe { mpmc_close(self.raw) };
    }
}

impl<T: Copy + Send> Drop for Queue<T> {
    fn drop(&mut self) {
        // SAFETY: &mut self proves that no thread is inside a call.
        unsafe { mpmc_destroy(self.raw) }
    }
}

#[derive(Clone, Copy)]
struct Job {
    id: u32,
    amount: f64,
}

fn main() {
    let queue = Queue::<Job>::new(1024).expect("mpmc_create");
    let total: f64 = std::thread::scope(|scope| {
        let work = || {
            std::iter::from_fn(|| queue.pop())
                .filter(|job| job.id != 0)
                .map(|job| job.amount)
                .sum::<f64>()
        };
        let workers = [scope.spawn(work), scope.spawn(work)];
        for id in 1..=1000 {
            queue.push(Job { id, amount: 0.5 });
        }
        queue.close();
        workers
            .into_iter()
            .map(|worker| worker.join().unwrap())
            .sum()
    });
    println!("{total:.1}");
}
