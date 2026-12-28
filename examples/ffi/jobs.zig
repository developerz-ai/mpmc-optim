//! Untested: no Zig toolchain where this was written.
//!
//! Jobs from one thread, worked off by two others.
//!   zig run jobs.zig <prefix>/lib/libmpmc.a -lc

const std = @import("std");

const Queue = opaque {};
const Options = extern struct {
    struct_size: u32 = @sizeOf(Options),
    flags: u32 = 0,
    capacity: u64,
    element_size: u32,
    wait: u32 = 0,
    memory: u32 = 0,
    reserved: u32 = 0,
};
const ok = 0;

extern fn mpmc_create(options: *const Options, queue: *?*Queue) i32;
extern fn mpmc_destroy(queue: *Queue) void;
extern fn mpmc_push(queue: *Queue, item: *const anyopaque) i32;
extern fn mpmc_pop(queue: *Queue, item: *anyopaque) i32;
extern fn mpmc_close(queue: *Queue) i32;

const Job = extern struct { id: u32, amount: f64 };

fn work(queue: *Queue, total: *f64) void {
    var next: Job = undefined;
    while (mpmc_pop(queue, &next) == ok) total.* += next.amount;
}

pub fn main() !void {
    var created: ?*Queue = null;
    const options = Options{ .capacity = 1024, .element_size = @sizeOf(Job) };
    if (mpmc_create(&options, &created) != ok) return error.CreateFailed;
    const queue = created.?;

    var totals = [_]f64{ 0, 0 };
    var workers: [2]std.Thread = undefined;
    for (&workers, &totals) |*worker, *total| {
        worker.* = try std.Thread.spawn(.{}, work, .{ queue, total });
    }

    var id: u32 = 1;
    while (id <= 1000) : (id += 1) {
        const next = Job{ .id = id, .amount = 0.5 };
        _ = mpmc_push(queue, &next);
    }
    _ = mpmc_close(queue);

    for (workers) |worker| worker.join();
    mpmc_destroy(queue);
    std.debug.print("{d:.1}\n", .{totals[0] + totals[1]});
}
