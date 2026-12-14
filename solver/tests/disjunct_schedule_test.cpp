// Copyright 2026 Yi-Nung Tsao
//
// Host test of the subproblems of `-jet_disjuncts interleaved` (`include/jet_subproblems.hpp`): the
// blocks of the kernel are threads that take subproblems (a disjunct and a path), dive along the path
// as `gpu_fbarebones_solve` does, and skip the subtree of a leaf met while diving. The trees of the
// disjuncts are random: a node is a leaf with some probability (a hash of the disjunct, the depth and
// the prefix of the path), and a disjunct may be a leaf at its root (proved by the root propagation).
//
// It checks, for random trees, numbers of disjuncts, depths and threads:
//   * every path of every disjunct whose dive reaches the full depth without meeting a leaf is solved
//     exactly once (no subproblem lost, none solved twice), in particular never skipped because of a
//     leaf of another disjunct;
//   * a path whose dive meets a leaf is never solved;
//   * the first `D` subproblems taken (one thread, in order) are in `D` distinct disjuncts (the
//     disjuncts are taken in turn), and a disjunct whose root is a leaf receives no more than its first
//     subproblem;
//   * every thread ends (no subproblem left).
//
// Build (no dependency besides `battery/utility.hpp` for `CUDA` and `INLINE`):
//   clang++ -std=c++20 -O1 -pthread -I../cuda-battery/include -Iinclude tests/disjunct_schedule_test.cpp -o disjunct_schedule_test
//   ./disjunct_schedule_test [instances=300] [seed=1]

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <thread>
#include <vector>

#include "jet_subproblems.hpp"

using jet::subproblems::counter_t;

struct HostAtomics {
  static counter_t add(counter_t* p, counter_t v) { return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST); }
  static void raise(counter_t* p, counter_t v) {
    counter_t cur = __atomic_load_n(p, __ATOMIC_SEQ_CST);
    while(cur < v && !__atomic_compare_exchange_n(p, &cur, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {}
  }
  static counter_t load(const counter_t* p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
};

/** The random trees: the node of `depth` decisions with the prefix `prefix` of a path of the disjunct
 * `d` is a leaf with probability `leaf_rate` (and the root of a disjunct with `root_leaf`). */
struct Trees {
  unsigned salt;
  double leaf_rate;
  std::vector<bool> root_leaf;
  bool is_leaf(int d, int depth, counter_t prefix) const {
    if(depth == 0) { return root_leaf[d]; }
    unsigned long long h = (unsigned long long)salt * 0x9E3779B97F4A7C15ull;
    h ^= ((unsigned long long)d << 48) ^ ((unsigned long long)depth << 40) ^ prefix;
    h ^= h >> 31; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 29; h *= 0x94D049BB133111EBull; h ^= h >> 32;
    return (double)(h % 1000000) / 1e6 < leaf_rate;
  }
  /** The depth of the first leaf met by the dive along `path` (`power` decisions), or -1. */
  int dive(int d, counter_t path, int power) const {
    for(int depth = 0; depth < power; ++depth) {
      if(is_leaf(d, depth, path >> (power - depth))) { return depth; }
    }
    return -1;
  }
};

int main(int argc, char** argv) {
  const int instances = argc > 1 ? std::atoi(argv[1]) : 300;
  const unsigned seed = argc > 2 ? (unsigned)std::atoi(argv[2]) : 1u;
  std::mt19937 gen(seed);
  long errors = 0, solved_total = 0, skips_total = 0, fair_checks = 0;
  for(int t = 0; t < instances; ++t) {
    const int D = 1 + (int)(gen() % 10);
    const int power = (int)(gen() % 9);
    const counter_t P = counter_t{1} << power;
    const int threads = 1 + (int)(gen() % 12);
    Trees trees{(unsigned)gen(), std::uniform_real_distribution<double>(0.0, 0.35)(gen), std::vector<bool>(D, false)};
    for(int d = 0; d < D; ++d) { trees.root_leaf[d] = (gen() % 5 == 0); }
    std::vector<counter_t> next_path(D, 0);
    counter_t ticket = 0;
    std::vector<std::atomic<int>> solved(D * P);
    for(auto& c : solved) { c = 0; }
    std::atomic<long> skips{0};
    /** The first subproblems taken by one thread, in order, for the fairness check. */
    std::vector<int> first_disjuncts;
    auto block = [&](bool record, unsigned thread_seed) {
      std::mt19937 local(thread_seed);
      int d; counter_t path;
      while(jet::subproblems::take<HostAtomics>(&ticket, next_path.data(), D, P, d, path)) {
        if(record) { first_disjuncts.push_back(d); }
        const int leaf = trees.dive(d, path, power);
        if(leaf >= 0) {
          /** The leaf at `depth = leaf`: `remaining_depth = power - leaf` decisions not taken. */
          jet::subproblems::skip<HostAtomics>(next_path.data(), d, path, power - leaf);
          ++skips;
        }
        else {
          solved[d * P + path]++;
        }
        if(!record && (local() % 3 == 0)) { std::this_thread::yield(); }
      }
    };
    if(t % 2 == 0) {
      block(true, 0u);
    }
    else {
      std::vector<std::thread> pool;
      for(int k = 0; k < threads; ++k) { pool.emplace_back(block, false, (unsigned)gen()); }
      for(auto& th : pool) { th.join(); }
    }
    for(int d = 0; d < D; ++d) {
      for(counter_t p = 0; p < P; ++p) {
        const int expected = trees.dive(d, p, power) < 0 ? 1 : 0;
        if(solved[d * P + p] != expected) {
          if(errors < 10) { printf("  instance %d: disjunct %d path %llu solved %d times, expected %d\n", t, d, p, (int)solved[d * P + p], expected); }
          ++errors;
        }
        solved_total += solved[d * P + p];
      }
    }
    skips_total += skips;
    if(t % 2 == 0) {
      /** One thread: the first `D` subproblems are in distinct disjuncts, unless a disjunct is exhausted
       * before (a root leaf exhausts its disjunct at once, other leaves only with `P` small). */
      std::vector<int> seen(D, 0);
      const size_t n = std::min<size_t>(first_disjuncts.size(), D);
      bool exhausted_early = false;
      for(int d = 0; d < D; ++d) { exhausted_early = exhausted_early || trees.root_leaf[d] || P <= 2; }
      for(size_t k = 0; k < n; ++k) { seen[first_disjuncts[k]]++; }
      if(!exhausted_early) {
        ++fair_checks;
        for(int d = 0; d < D; ++d) {
          if(seen[d] != 1) { if(errors < 10) { printf("  instance %d: disjunct %d taken %d times among the first %d\n", t, d, seen[d], D); } ++errors; break; }
        }
      }
      for(int d = 0; d < D; ++d) {
        if(trees.root_leaf[d]) {
          int taken = 0;
          for(int x : first_disjuncts) { taken += (x == d); }
          if(taken != 1) { if(errors < 10) { printf("  instance %d: disjunct %d (root leaf) taken %d times\n", t, d, taken); } ++errors; }
        }
      }
    }
  }
  printf("instances: %d, subproblems solved: %ld, subtrees skipped: %ld, fairness checks: %ld\n", instances, solved_total, skips_total, fair_checks);
  printf("errors: %ld\n", errors);
  return errors == 0 ? 0 : 1;
}
