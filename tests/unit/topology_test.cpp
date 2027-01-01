// The shard-count helper: its parsers on text, its reader on directory trees made here, garbage
// included, and the rule that turns the facts into a count. No test depends on this machine.
#include <mpmc/topology.hpp>

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>

#if defined(__linux__)
#include <sched.h>
#endif

#include "support/check.hpp"

namespace topology = mpmc::topology;
using topology::cpu_facts;
using topology::cpu_set;

namespace {

// How many CPUs a list names, or `malformed`.
constexpr std::size_t malformed = ~std::size_t{0};
constexpr std::size_t listed(std::string_view text) {
  cpu_set set;
  return topology::parse::cpu_list(text, set) ? set.count() : malformed;
}
static_assert(listed("0") == 1 && listed("0-3\n") == 4 && listed(" 0-3,8,10-11 ") == 7);
static_assert(listed("5,5,4-6") == 3);     // the same CPU twice is one CPU
static_assert(listed("4000-5000") == 96);  // beyond max_cpus is ignored
static_assert(listed("") == malformed && listed("\n") == malformed);
static_assert(listed("banana") == malformed && listed("3-1") == malformed);
static_assert(listed("1,") == malformed && listed(",1") == malformed &&
              listed("1,,2") == malformed);
static_assert(listed("-3") == malformed && listed("1-") == malformed);
static_assert(listed("1-2-3") == malformed && listed("0x10") == malformed);
static_assert(listed("1 2") == malformed && listed("99999999999999999999") == malformed);

// Every cut of a parser, at the very end of its text: "1-" and "1," above for cpu_list, a space or a
// newline that comes last here. A constant expression cannot throw, so none of them goes past it.
static_assert(topology::parse::cpu_max("1 ") == 0 && topology::parse::cpu_max(" 1") == 0);
static_assert(topology::parse::cgroup_path("\n").empty() &&
              topology::parse::cgroup_path("0::/") == "/");
static_assert(topology::parse::trimmed("a") == "a" && topology::parse::trimmed(" \n").empty());
// And if one did, it would get nothing, where substr throws.
static_assert(topology::parse::cut("ab", 0) == "ab" && topology::parse::cut("ab", 1, 9) == "b");
static_assert(topology::parse::cut("ab", 0, 1) == "a" && topology::parse::cut("ab", 2).empty());
static_assert(topology::parse::cut("ab", 3).empty() && topology::parse::cut({}, 1).empty());

static_assert(topology::parse::cpu_max("max 100000\n") == 0);
static_assert(topology::parse::cpu_max("200000 100000\n") == 2);
static_assert(topology::parse::cpu_max("150000 100000") == 2);  // rounded up
static_assert(topology::parse::cpu_max("1 100000") == 1);
static_assert(topology::parse::cpu_max("") == 0 && topology::parse::cpu_max("100000") == 0);
static_assert(topology::parse::cpu_max("-5 100000") == 0);
static_assert(topology::parse::cpu_max("100000 0") == 0 && topology::parse::cpu_max("0 1") == 0);
static_assert(topology::parse::cpu_max("1e5 100000") == 0);
static_assert(topology::parse::cpu_max("100000 100000 7") == 0);
static_assert(topology::parse::cpu_max("99999999999999999999 1") == 0);

static_assert(topology::parse::cgroup_path("0::/user.slice/a.scope\n") == "/user.slice/a.scope");
static_assert(topology::parse::cgroup_path("12:cpu,cpuacct:/x\n0::/\n") == "/");
static_assert(topology::parse::cgroup_path("12:cpu,cpuacct:/x\n").empty());  // cgroup v1 only
static_assert(topology::parse::cgroup_path("0::relative\n").empty());
static_assert(topology::parse::cgroup_path("").empty());

// One shard per cache group, never more than the CPUs there are or the quota pays for.
static_assert(topology::shard_count({.cpus = 64, .quota_cpus = 0, .cache_groups = 8}) == 8);
static_assert(topology::shard_count({.cpus = 64, .quota_cpus = 2, .cache_groups = 8}) == 2);
static_assert(topology::shard_count({.cpus = 2, .quota_cpus = 16, .cache_groups = 8}) == 2);
static_assert(topology::shard_count({.cpus = 16, .quota_cpus = 0, .cache_groups = 1}) == 1);
static_assert(topology::shard_count({.cpus = 16, .quota_cpus = 0, .cache_groups = 0}) == 1);
static_assert(topology::shard_count({.cpus = 0, .quota_cpus = 0, .cache_groups = 4}) == 4);
static_assert(topology::shard_count({.cpus = 0, .quota_cpus = 3, .cache_groups = 4}) == 3);
static_assert(topology::shard_count({}) == 1);
static_assert(topology::shard_count({.cpus = 512, .quota_cpus = 0, .cache_groups = 128}) == 64);
static_assert(topology::shard_count({.cpus = 512, .quota_cpus = 0, .cache_groups = 128}, 4) == 4);
static_assert(topology::shard_count({.cpus = 8, .quota_cpus = 0, .cache_groups = 8}, 0) == 1);

// A directory that stands for "/", removed when the test is over.
class tree {
  std::filesystem::path root_;

 public:
  explicit tree(std::string_view name)
      : root_(std::filesystem::temp_directory_path() /
              ("mpmc-topology-" + std::to_string(mpmc_test::seed()) + "-" + std::string(name))) {
    std::filesystem::remove_all(root_);
    std::filesystem::create_directories(root_);
  }
  tree(const tree&) = delete;
  tree& operator=(const tree&) = delete;
  ~tree() { std::filesystem::remove_all(root_); }

  void write(const std::string& file, std::string_view text) const {
    const std::filesystem::path path = root_ / file;
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
  }
  // `groups` last-level caches of `per_group` CPUs each: L1d, L1i and L2 per CPU, then one L3.
  void machine(std::size_t groups, std::size_t per_group) const {
    const std::size_t cpus = groups * per_group;
    write("sys/devices/system/cpu/online", "0-" + std::to_string(cpus - 1) + "\n");
    for (std::size_t cpu = 0; cpu < cpus; ++cpu) {
      const std::size_t first = cpu / per_group * per_group;
      const std::string own = std::to_string(cpu) + "\n";
      cache(cpu, 0, "1", "Data", own);
      cache(cpu, 1, "1", "Instruction", own);
      cache(cpu, 2, "2", "Unified", own);
      cache(cpu, 3, "3", "Unified",
            std::to_string(first) + "-" + std::to_string(first + per_group - 1) + "\n");
    }
  }
  void cache(std::size_t cpu, int index, std::string_view level, std::string_view type,
             std::string_view shared) const {
    const std::string dir = "sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cache/index" +
                            std::to_string(index) + "/";
    write(dir + "level", std::string(level) + "\n");
    write(dir + "type", std::string(type) + "\n");
    write(dir + "shared_cpu_list", shared);
  }
  [[nodiscard]] cpu_facts read(const cpu_set* allowed = nullptr) const {
    return topology::read(root_.string(), allowed);
  }
};

void check_facts(const cpu_facts& got, const cpu_facts& want) {
  MPMC_CHECK_EQ(got.cpus, want.cpus);
  MPMC_CHECK_EQ(got.quota_cpus, want.quota_cpus);
  MPMC_CHECK_EQ(got.cache_groups, want.cache_groups);
}

}  // namespace

TEST("topology: cache groups of a machine, and of the CPUs the mask allows") {
  const tree t("groups");
  t.machine(4, 8);
  check_facts(t.read(), {.cpus = 32, .quota_cpus = 0, .cache_groups = 4});
  MPMC_CHECK_EQ(topology::shard_count(t.read()), 4);

  cpu_set two_groups;  // three CPUs in two of the groups
  for (const std::size_t cpu : {1U, 2U, 17U}) two_groups.add(cpu);
  check_facts(t.read(&two_groups), {.cpus = 3, .quota_cpus = 0, .cache_groups = 2});
  cpu_set one;
  one.add(31);
  check_facts(t.read(&one), {.cpus = 1, .quota_cpus = 0, .cache_groups = 1});
  const cpu_set none;
  MPMC_CHECK_EQ(topology::shard_count(t.read(&none)), 1);
}

TEST("topology: the last level is the highest data cache, whatever its index") {
  const tree arm("l2-is-last");  // no L3: every core is its own group
  arm.write("sys/devices/system/cpu/online", "0-3\n");
  for (std::size_t cpu = 0; cpu < 4; ++cpu) {
    arm.cache(cpu, 0, "1", "Data", std::to_string(cpu));
    arm.cache(cpu, 1, "1", "Instruction", std::to_string(cpu));
    arm.cache(cpu, 2, "2", "Unified", std::to_string(cpu));
  }
  check_facts(arm.read(), {.cpus = 4, .quota_cpus = 0, .cache_groups = 4});

  const tree l4("l4");  // an L4 over everything, listed before the L3
  l4.write("sys/devices/system/cpu/online", "0-3\n");
  for (std::size_t cpu = 0; cpu < 4; ++cpu) {
    l4.cache(cpu, 0, "4", "Unified", "0-3");
    l4.cache(cpu, 1, "3", "Unified", cpu < 2 ? "0-1" : "2-3");
    l4.cache(cpu, 2, "9", "Instruction", std::to_string(cpu));  // never a group
  }
  check_facts(l4.read(), {.cpus = 4, .quota_cpus = 0, .cache_groups = 1});
}

TEST("topology: the cgroup quota is the tightest from the group up to the root") {
  const tree nested("nested");
  nested.machine(4, 2);
  nested.write("proc/self/cgroup", "12:cpu,cpuacct:/old\n0::/pod/app\n");
  nested.write("sys/fs/cgroup/pod/app/cpu.max", "max 100000\n");
  nested.write("sys/fs/cgroup/pod/cpu.max", "250000 100000\n");
  check_facts(nested.read(), {.cpus = 8, .quota_cpus = 3, .cache_groups = 4});
  MPMC_CHECK_EQ(topology::shard_count(nested.read()), 3);
  nested.write("sys/fs/cgroup/pod/app/cpu.max", "100000 100000\n");
  MPMC_CHECK_EQ(topology::shard_count(nested.read()), 1);

  const tree container("container");  // its own group is the root it can see
  container.machine(2, 2);
  container.write("proc/self/cgroup", "0::/\n");
  container.write("sys/fs/cgroup/cpu.max", "150000 100000\n");
  check_facts(container.read(), {.cpus = 4, .quota_cpus = 2, .cache_groups = 2});

  const tree v1("cgroup-v1");
  v1.machine(2, 2);
  v1.write("proc/self/cgroup", "5:cpu,cpuacct:/limited\n");
  v1.write("sys/fs/cgroup/limited/cpu.max", "100000 100000\n");  // not what a v1 line names
  MPMC_CHECK_EQ(v1.read().quota_cpus, 0);
}

// Red first: with the checks of parse::cpu_list or last_level_cache removed, these count groups
// that are not there.
TEST("topology: missing and malformed files give the fallback") {
  const tree empty("empty");
  check_facts(empty.read(), {});
  MPMC_CHECK_EQ(topology::shard_count(empty.read()), 1);
  check_facts(topology::read("/nonexistent/mpmc/root"), {});
  check_facts(topology::read(std::string(600, 'x')), {});  // a root too long for any path

  const std::string binary("\0\xff\x01 0-3\n\0", 9);
  const std::string huge(20000, '1');
  for (const std::string_view garbage :
       {std::string_view("banana\n"), std::string_view(""), std::string_view("3-1\n"),
        std::string_view("0-\n"), std::string_view("4-7\n"), std::string_view(binary),
        std::string_view(huge)}) {
    const tree t("garbage");
    t.machine(2, 2);
    // CPU 2 claims a cache it does not belong to, or says nothing a kernel would say.
    t.cache(2, 3, "3", "Unified", garbage);
    const cpu_facts facts = t.read();
    MPMC_CHECK_EQ(facts.cpus, 4);
    MPMC_CHECK_EQ(facts.cache_groups, 0);  // unknown, not a guess
    MPMC_CHECK_EQ(topology::shard_count(facts), 1);

    t.machine(2, 2);
    t.write("sys/devices/system/cpu/cpu0/cache/index0/level", garbage);
    MPMC_CHECK_EQ(t.read().cache_groups, 0);

    t.machine(2, 2);
    t.write("sys/devices/system/cpu/online", garbage);
    MPMC_CHECK_EQ(t.read().cpus, garbage == "4-7\n" ? 4U : 0U);
    MPMC_CHECK_EQ(topology::shard_count(t.read()), 1);  // CPUs 4 to 7 have no cache directory

    t.machine(2, 2);
    t.write("proc/self/cgroup", "0::/a\n");
    t.write("sys/fs/cgroup/a/cpu.max", garbage);
    check_facts(t.read(), {.cpus = 4, .quota_cpus = 0, .cache_groups = 2});
    t.write("proc/self/cgroup", garbage);
    check_facts(t.read(), {.cpus = 4, .quota_cpus = 0, .cache_groups = 2});
  }

  const tree deep("deep");  // a group path that fits no buffer is no quota
  deep.machine(1, 2);
  deep.write("proc/self/cgroup", "0::/" + std::string(700, 'd') + "\n");
  check_facts(deep.read(), {.cpus = 2, .quota_cpus = 0, .cache_groups = 1});
}

// The kernel's files end below one page. What fills the buffer may be cut off, so it counts for nothing.
TEST("topology: a file is read up to one page, and not in part") {
  const auto padded = [](std::string text, std::size_t size) {
    text.resize(size, ' ');
    return text;
  };
  const tree t("page");
  t.machine(2, 2);
  t.write("sys/devices/system/cpu/online", padded("0-3", 4095));
  t.cache(2, 3, "3", "Unified", padded("2-3", 4095));
  t.write("proc/self/cgroup", "7:cpu:/" + std::string(3000, 'v') + "\n0::/a\n");
  t.write("sys/fs/cgroup/a/cpu.max", "100000 100000\n");
  check_facts(t.read(), {.cpus = 4, .quota_cpus = 1, .cache_groups = 2});

  t.cache(2, 3, "3", "Unified", padded("2-3", 4096));
  MPMC_CHECK_EQ(t.read().cache_groups, 0);
  t.write("proc/self/cgroup", padded("0::/a\n", 4096));
  MPMC_CHECK_EQ(t.read().quota_cpus, 0);
  t.write("sys/devices/system/cpu/online", padded("0-3", 4096));
  MPMC_CHECK_EQ(t.read().cpus, 0);
}

TEST("topology: a container that hides sysfs, and a machine with one cache group") {
  const tree bare("no-cache-dirs");  // CPUs are listed, their cache directories are not
  bare.write("sys/devices/system/cpu/online", "0-7\n");
  bare.write("proc/self/cgroup", "0::/\n");
  bare.write("sys/fs/cgroup/cpu.max", "400000 100000\n");
  check_facts(bare.read(), {.cpus = 8, .quota_cpus = 4, .cache_groups = 0});
  MPMC_CHECK_EQ(topology::shard_count(bare.read()), 1);  // unknown groups: one ring

  const tree no_sys("no-sysfs");  // only the cgroup files are there
  no_sys.write("proc/self/cgroup", "0::/\n");
  no_sys.write("sys/fs/cgroup/cpu.max", "200000 100000\n");
  check_facts(no_sys.read(), {.cpus = 0, .quota_cpus = 2, .cache_groups = 0});
  cpu_set allowed;  // the mask still comes from the system call
  for (std::size_t cpu = 0; cpu < 6; ++cpu) allowed.add(cpu);
  check_facts(no_sys.read(&allowed), {.cpus = 6, .quota_cpus = 2, .cache_groups = 0});
  MPMC_CHECK_EQ(topology::shard_count(no_sys.read(&allowed)), 1);

  const tree one("one-group");  // one socket, one node, one L3 over every CPU
  one.machine(1, 16);
  check_facts(one.read(), {.cpus = 16, .quota_cpus = 0, .cache_groups = 1});
  MPMC_CHECK_EQ(topology::shard_count(one.read()), 1);
}

TEST("topology: this machine gives a count a queue can be built with") {
  const cpu_facts facts = topology::detect();
  const std::size_t shards = topology::suggested_shards();
  std::printf("  cpus %zu, quota %zu, cache groups %zu: %zu shard(s)\n", facts.cpus,
              facts.quota_cpus, facts.cache_groups, shards);
  MPMC_CHECK(shards >= 1 && shards <= 64);
  MPMC_CHECK(facts.cpus == 0 || shards <= facts.cpus);
  MPMC_CHECK_EQ(shards, topology::shard_count(facts));
  MPMC_CHECK_EQ(topology::suggested_shards(1), 1);
}

#if defined(__linux__)
// Red first: with read("") in place of the mask, the facts do not change with the affinity.
TEST("topology: a thread that may run on one CPU is told one shard") {
  std::size_t cpus = 0;
  std::size_t shards = 0;
  std::thread([&] {
    cpu_set_t mask;
    CPU_ZERO(&mask);
    CPU_SET(static_cast<std::size_t>(sched_getcpu()), &mask);
    if (sched_setaffinity(0, sizeof mask, &mask) != 0) return;  // this thread only
    cpus = topology::detect().cpus;
    shards = topology::suggested_shards();
  }).join();
  MPMC_CHECK_EQ(cpus, 1);
  MPMC_CHECK_EQ(shards, 1);
}
#endif
