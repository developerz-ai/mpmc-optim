// Round trip of one element through two queues between two threads.
#pragma once

#include <cstdint>
#include <functional>

#include "runner.hpp"

namespace bench {

struct ping_pong_steps {
  std::function<void(worker&, const team&, const window&)> serve;
  std::function<void(worker&)> echo;
  std::function<bool()> left_over;  // an element is still in one of the queues
};
void run_steps(const cell& c, const ping_pong_steps& steps, outcome& out);

template <class Q, class T, wait_mode W>
outcome run_ping_pong(const cell& c) {
  Q ping(c);
  Q pong(c);
  outcome out = describe_storage(ping);
  const ping_pong_steps steps{
      .serve =
          [&](worker& me, const team& crew, const window& w) {
            auto to = ping.producer();
            auto from = pong.consumer();
            T item = make_item<T>(1);
            std::uint64_t sent = now_ns();
            while (!crew.stopping()) {
              push_one<W>(to, item, me.failed);
              pop_one<W>(from, item, me.failed);
              const std::uint64_t back = now_ns();
              if (sent >= w.from) me.latency.record(back - sent);
              sent = back;
              me.sum += item.id++;
              me.publish(++me.count);
            }
            push_one<W>(to, make_item<T>(poison), me.failed);
          },
      .echo =
          [&](worker& me) {
            auto from = ping.consumer();
            auto to = pong.producer();
            for (T item = make_item<T>(0);;) {
              pop_one<W>(from, item, me.failed);
              if (item.id == poison) return;
              me.sum += item.id;
              push_one<W>(to, item, me.failed);
              me.publish(++me.count);
            }
          },
      .left_over =
          [&] {
            T item = make_item<T>(0);
            return ping.consumer().try_pop(item) || pong.consumer().try_pop(item);
          },
  };
  run_steps(c, steps, out);
  return out;
}

}  // namespace bench
