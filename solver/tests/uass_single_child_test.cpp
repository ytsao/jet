// Copyright 2026 Yi-Nung Tsao
//
// Host test of the ropes of the decisions with a single child (`LB_SPLIT`, `UB_SPLIT` and `MID_SPLIT`
// on a domain of width at most `epsilon`, the underapproximation of `-arch jet` and
// `-arch fbarebones`).
//
// The bookkeeping of the decisions runs on the GPU (`BlockData::push_decision` and the backtracking of
// the main loop of `gpu_fbarebones_solve`), so this test replays it on the CPU, with the real
// `LightBranch<FItv>` of lala-power and the lines of Turbo copied as they are:
//   push_decision:  ropes[0] = depth + 1;  ropes[1] = <rope of the parent>;  (new) if single child, ropes[0] = ropes[1];
//   apply:          embed(var, decisions[depth-1].next());
//   backtrack:      depth = decisions[depth-1].ropes[current_idx];  if -1, the search is over;
//                   embed(var, decisions[depth-1].next());
//   dive:           (new) a right branch of a decision with a single child is skipped.
// It checks that
//   1. the right child of a decision with a single child is never visited, whether its slot is fresh
//      (`children[1]` at its default `[-oo, +oo]`) or reused (`children[1]` left by an older decision);
//   2. the descendants of such a decision backtrack to the right ancestor;
//   3. a tree of decisions with two children is explored exactly as before the change;
//   4. `ropes[0] == ropes[1]` holds for a decision with a single child only (what the dive tests).
//
// Build (from the turbo root, with the lala dependencies next to it):
//   g++ -std=c++20 -O1 -I../cuda-battery/include -I../lala-core/include -I../lala-power/include
//     tests/uass_single_child_test.cpp -o uass_single_child_test

#include <cstdio>
#include <string>
#include <vector>

#include "battery/allocator.hpp"
#include "lala/logic/logic.hpp"
#include "lala/interval.hpp"
#include "lala/light_branch.hpp"

using namespace lala;
using FItv = Interval<FLB<float, battery::atomic_memory<>>>;
using Branch = LightBranch<FItv>;

/** The decisions of one block, as `BlockData::decisions` (default-constructed slots, reused). */
struct Search {
  std::vector<Branch>* decisions;
  int depth = 0;
  bool with_fix;
  std::vector<std::string> trace;

  explicit Search(bool with_fix): decisions(new std::vector<Branch>(16)), with_fix(with_fix) {}

  Branch& at(int d) { return (*decisions)[d]; }

  void record(const char* what, int d, const FItv& c) {
    char buf[96];
    snprintf(buf, sizeof(buf), "%s X_%d=[%g,%g]", what, at(d).var.vid(), (double)c.lb().value(), (double)c.ub().value());
    trace.push_back(buf);
  }

  /** `push_decision`: two children `[lb, mid]`, `[mid, ub]`, or the single child `[mid, mid]`. */
  void push(int var, float lb, float ub, bool single_child) {
    at(depth).var = AVar(0, var);
    at(depth).current_idx = -1;
    const float mid = (lb + ub) / 2;
    if(single_child) { at(depth).children[0] = FItv(mid, mid); }
    else { at(depth).children[0] = FItv(lb, mid); at(depth).children[1] = FItv(mid, ub); }
    at(depth).ropes[0] = depth + 1;
    at(depth).ropes[1] = depth > 0 ? at(depth-1).ropes[at(depth-1).current_idx] : -1;
    if(with_fix && single_child) { at(depth).ropes[0] = at(depth).ropes[1]; }
    ++depth;
    record("left", depth - 1, at(depth - 1).next());
  }

  /** A leaf: the backtracking of the main loop. Returns `false` when the search is over. */
  bool leaf() {
    depth = at(depth-1).ropes[at(depth-1).current_idx];
    if(depth == -1) { trace.push_back("over"); return false; }
    record("right", depth - 1, at(depth - 1).next());
    return true;
  }
};

static int failures = 0;
static void check(bool ok, const char* what) {
  printf("  [%s] %s\n", ok ? "ok" : "FAIL", what);
  failures += !ok;
}
static bool visits_right_of(const Search& s, int var) {
  const std::string key = "right X_" + std::to_string(var) + "=";
  for(const auto& t : s.trace) { if(t.rfind(key, 0) == 0) { return true; } }
  return false;
}
static void print(const Search& s) {
  printf("   ");
  for(const auto& t : s.trace) { printf(" %s;", t.c_str()); }
  printf("\n");
}

int main() {
  const float eps = 1e-7f;
  printf("1. A decision with a single child in a fresh slot (children[1] = [-oo, +oo])\n");
  for(bool fix : {false, true}) {
    Search s(fix);
    s.push(0, 0.0f, 1.0f, false);          // depth 0: split of X_0
    s.push(1, 0.25f, 0.25f + eps, true);   // depth 1: the point of X_1
    s.leaf();                              // the point is refuted
    if(s.depth != -1) { s.leaf(); }        // the next node is a leaf too
    printf("  %s:\n", fix ? "with the change" : "before");
    print(s);
    if(fix) {
      check(!visits_right_of(s, 1), "the right child of X_1 is not visited");
      check(visits_right_of(s, 0), "the search goes on with the right child of X_0");
    }
    else {
      check(visits_right_of(s, 1), "(before) the right child of X_1 is visited");
    }
  }

  printf("2. A reused slot (children[1] left by an older split of X_3)\n");
  for(bool fix : {false, true}) {
    Search s(fix);
    s.push(0, 0.0f, 1.0f, false);
    s.push(3, -2.0f, 2.0f, false);         // depth 1: split of X_3, both children explored
    s.leaf(); s.leaf();                    // back to the right child of X_0
    s.push(1, 0.25f, 0.25f + eps, true);   // depth 1 again: the point of X_1 in the same slot
    s.leaf();
    printf("  %s:\n", fix ? "with the change" : "before");
    print(s);
    if(fix) {
      check(!visits_right_of(s, 1), "the right child of X_1 (the stale [0, 2]) is not visited");
      check(s.trace.back() == "over", "the search is over");
    }
    else {
      check(visits_right_of(s, 1), "(before) the stale [0, 2] is embedded into X_1");
    }
  }

  printf("3. Descendants of a decision with a single child\n");
  {
    Search s(true);
    s.push(0, 0.0f, 1.0f, false);          // depth 0: split of X_0
    s.push(1, 0.25f, 0.25f + eps, true);   // depth 1: the point of X_1
    s.push(2, -1.0f, 1.0f, false);         // depth 2: split of X_2 under it
    s.leaf();                              // left of X_2 -> right of X_2
    s.leaf();                              // right of X_2 -> right of X_0, not of X_1
    s.leaf();                              // right of X_0 is a leaf -> over
    print(s);
    check(visits_right_of(s, 2), "both children of X_2 are visited");
    check(!visits_right_of(s, 1), "the right child of X_1 is not visited");
    check(s.trace.size() == 6 && s.trace[4] == "right X_0=[0.5,1]" && s.trace[5] == "over",
      "after the subtree of X_2, the search goes on with the right child of X_0, then ends");
  }

  printf("4. Decisions with two children: the same exploration before and after the change\n");
  {
    std::vector<std::string> traces[2];
    for(int f = 0; f < 2; ++f) {
      Search s(f == 1);
      s.push(0, 0.0f, 1.0f, false);
      s.push(1, 0.0f, 1.0f, false);
      s.push(2, 0.0f, 1.0f, false);
      s.leaf();                            // leaves of X_2
      s.leaf();                            // -> right of X_1
      s.push(2, 0.0f, 1.0f, false);
      s.leaf(); s.leaf();                  // -> right of X_0
      s.push(1, 0.0f, 1.0f, false);
      s.leaf(); s.leaf();
      traces[f] = s.trace;
    }
    check(traces[0] == traces[1], "identical traces");
    check(traces[1].back() == "over", "the whole tree is explored");
  }

  printf("5. The test of the dive: ropes[0] == ropes[1] for a single child only\n");
  {
    Search s(true);
    s.push(0, 0.0f, 1.0f, false);
    const bool two0 = s.at(0).ropes[0] != s.at(0).ropes[1];
    s.push(1, 0.0f, 1.0f, false);
    const bool two1 = s.at(1).ropes[0] != s.at(1).ropes[1];
    s.push(2, 0.25f, 0.25f + eps, true);
    const bool single2 = s.at(2).ropes[0] == s.at(2).ropes[1];
    Search root(true);
    root.push(4, 0.25f, 0.25f + eps, true);  // at depth 0, as in the dive
    const bool single_root = root.at(0).ropes[0] == root.at(0).ropes[1];
    check(two0 && two1, "two children: ropes[0] != ropes[1]");
    check(single2 && single_root, "single child: ropes[0] == ropes[1], at depth 0 too");
  }

  printf("%s\n", failures == 0 ? "all checks passed" : "SOME CHECKS FAILED");
  return failures != 0;
}
