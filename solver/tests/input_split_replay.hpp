// Copyright 2026 Yi-Nung Tsao
//
// The input split of `-arch jet` and `-arch fbarebones` replayed on one thread, for the host tests
// (`tests/uass_search_test.cpp`, `tests/relu_split_test.cpp` with `-relu_leaf input`):
//   * `split`: the lines of `BlockData::split`, `lattice_smallest_split` (every variable order),
//     `input_order_split` and `push_decision` (`split` and the value orders with an
//     underapproximation), with `uass::mark` and `uass::push_point_decision` (the functions of the
//     kernel);
//   * `choose_input_children`: the same choices from the definition of the input split, for the
//     depth-first searches the replays of the kernel are compared with.

#ifndef TURBO_TESTS_INPUT_SPLIT_REPLAY_HPP
#define TURBO_TESTS_INPUT_SPLIT_REPLAY_HPP

#include "search_replay_common.hpp"

using VO = lala::VariableOrder;
using LO = lala::ValueOrder;

struct Strategy {
  VO var_order;
  LO val_order;
  float epsilon;
};

static bool is_finite_dom(const local_itv& dom) { return !dom.lb().is_top() && !dom.ub().is_top(); }
static bound_type width_of(const local_itv& dom) { return dom.width().ub().value(); }

/** The function `f` of `lattice_smallest_split` as a score, higher being preferred (the meet of `LB2`
 * is the maximum, the one of `UB2` the minimum). */
static bound_type order_score(VO order, const local_itv& dom) {
  switch(order) {
    case VO::FIRST_FAIL: return -width_of(dom);
    case VO::ANTI_FIRST_FAIL:
    case VO::GRA_ANTI_FIRST_FAIL: return width_of(dom);
    case VO::LARGEST: return dom.ub().value();
    case VO::SMALLEST: return -dom.lb().value();
    default: return 0;
  }
}

static bool uses_input_order_split(VO order) { return order == VO::INPUT_ORDER || order == VO::RANDOM; }

/** The members of `BlockData` used by the search (`split`, `relu_split::push_*`, `uass::*`). */
struct ReplayBlock {
  std::vector<LightBranch<FItv>> decisions;
  int depth = 0;
  int uass_depth = -1;
  int current_strategy = 0;
  int next_unassigned_var = 0;
  int snapshot_root_strategy = 0;
  int snapshot_next_unassigned_var = 0;
  ReplayBlock(): decisions(8) {}
};

/** `push_decision` of the kernel. Returns whether the decision underapproximates (computed here from
 * the children, independently of `uass::mark`). */
static bool push_decision(ReplayBlock& b, const NStore& store, LO val_order, int var, float epsilon) {
  auto& d = b.decisions[b.depth];
  d.var = AVar{AType{0}, var};
  d.current_idx = -1;
  const auto& dom = store[var];
  const bound_type lb = dom.lb().value(), ub = dom.ub().value();
  const bound_type mid = battery::midpoint(lb, ub);
  bool single_child = false;
  bool underapproximates = false;
  const bool small = uass::in_epsilon_box(dom, epsilon);
  switch(val_order) {
    case LO::SPLIT:
      d.children[0] = FItv(lb, mid); d.children[1] = FItv(mid, ub);
      break;
    case LO::REVERSE_SPLIT:
      d.children[0] = FItv(mid, ub); d.children[1] = FItv(lb, mid);
      break;
    case LO::LB_SPLIT:
    case LO::UB_SPLIT:
    case LO::MID_SPLIT:
      if(small) {
        underapproximates = true;
        single_child = true;
        const bound_type p = val_order == LO::LB_SPLIT ? lb : (val_order == LO::UB_SPLIT ? ub : mid);
        d.children[0] = FItv(p, p);
      }
      else { d.children[0] = FItv(lb, mid); d.children[1] = FItv(mid, ub); }
      break;
    case LO::MID_LB_SPLIT:
    case LO::MID_UB_SPLIT:
      if(small) {
        underapproximates = true;
        const bound_type p = val_order == LO::MID_LB_SPLIT ? lb : ub;
        d.children[0] = FItv(mid, mid); d.children[1] = FItv(p, p);
      }
      else { d.children[0] = FItv(lb, mid); d.children[1] = FItv(mid, ub); }
      break;
    default: assert(false);
  }
  if(underapproximates) { uass::mark(b); }
  uass::push_ropes(b, single_child);
  return (val_order != LO::SPLIT && val_order != LO::REVERSE_SPLIT && small);
}

/** `lattice_smallest_split` of the kernel, on one thread. Returns whether the decision pushed (if any)
 * underapproximates. */
static bool lattice_smallest_split(ReplayBlock& b, NStore& store, const Strategy& S, int n) {
  /** The variables wider than epsilon, from `next_unassigned_var`. */
  bool found = false;
  bound_type best = 0;
  int idx = n;
  for(int i = b.next_unassigned_var; i < n; ++i) {
    const auto& dom = store[i];
    if(uass::splittable(dom, S.epsilon)) {
      const bound_type s = order_score(S.var_order, dom);
      if(!found || s > best) { best = s; found = true; }
      idx = std::min(idx, i);
    }
  }
  if(found) {
    b.next_unassigned_var = idx;
    int sel = n;
    for(int i = b.next_unassigned_var; i < n && sel == n; ++i) {
      const auto& dom = store[i];
      if(uass::splittable(dom, S.epsilon) && order_score(S.var_order, dom) == best) { sel = i; }
    }
    return push_decision(b, store, S.val_order, sel, S.epsilon);
  }
  /** `SPLIT` on the epsilon-box: all the variables at their middle, a single child. */
  if(S.val_order == LO::SPLIT) {
    bool any = false;
    for(int i = 0; i < n; ++i) {
      const auto& dom = store[i];
      any = any || (uass::in_epsilon_box(dom, S.epsilon));
    }
    if(any) {
      for(int i = 0; i < n; ++i) {
        const auto& dom = store[i];
        if(dom.lb().value() != dom.ub().value() && is_finite_dom(dom)) {
          const bound_type mid = battery::midpoint(dom.lb().value(), dom.ub().value());
          store.embed(AVar{AType{0}, i}, FItv(mid, mid));
        }
      }
      uass::push_point_decision(b, AVar{AType{0}, 0}, FItv(store[0].lb().value(), store[0].ub().value()));
      return true;
    }
    return false;
  }
  /** The other value orders: one variable of the epsilon-box, from the first one. */
  idx = n;
  for(int i = 0; i < n; ++i) {
    const auto& dom = store[i];
    if(uass::in_epsilon_box(dom, S.epsilon)) {
      const bound_type s = order_score(S.var_order, dom);
      if(!found || s > best) { best = s; found = true; }
      idx = std::min(idx, i);
    }
  }
  if(found) {
    b.next_unassigned_var = idx;
    uass::mark(b);
    int sel = n;
    for(int i = b.next_unassigned_var; i < n && sel == n; ++i) {
      const auto& dom = store[i];
      if(uass::in_epsilon_box(dom, S.epsilon) && order_score(S.var_order, dom) == best) { sel = i; }
    }
    push_decision(b, store, S.val_order, sel, S.epsilon);
    return true;  // every decision of this branch is marked
  }
  return false;
}

/** `input_order_split` of the kernel (no underapproximation). */
static bool input_order_split(ReplayBlock& b, NStore& store, const Strategy& S, int n) {
  int idx = n;
  for(int i = b.next_unassigned_var; i < n && idx == n; ++i) {
    const auto& dom = store[i];
    if(uass::splittable(dom, S.epsilon)) { idx = i; }
  }
  b.next_unassigned_var = idx;
  if(idx != n) { return push_decision(b, store, S.val_order, idx, S.epsilon); }
  return false;
}

/** `BlockData::split` with a single strategy. Returns whether the decision underapproximates. */
static bool split(ReplayBlock& b, NStore& store, const Strategy& S, int n) {
  b.decisions[b.depth].var = AVar{};
  const int current_depth = b.depth;
  for(int i = b.current_strategy; i < 1; ++i) {
    const bool under = uses_input_order_split(S.var_order) ? input_order_split(b, store, S, n) : lattice_smallest_split(b, store, S, n);
    if(!b.decisions[current_depth].var.is_untyped()) { return under; }
    b.current_strategy++;
    b.next_unassigned_var = 0;
  }
  return false;
}

/** The children of a node of the input split, from its definition: the node is propagated and is
 * not a solution. A variable wider than epsilon and bisectable (`uass::splittable`; the best one for the variable order, the first one
 * for `input_order`) is split in two halves; on the epsilon-box, `split` fixes all the variables at
 * their middle at once (written in `st`, the child is then the point of the first variable), and the
 * other value orders one variable at a time; `input_order` has no underapproximation. `num == 0`:
 * nothing to branch on (the search is not exhaustive). `under`: the children underapproximate. */
struct InputChoice {
  int var = 0;
  int num = 0;
  local_itv c[2];
  bool under = false;
};

static InputChoice choose_input_children(NStore& st, const Strategy& S, int n0) {
  InputChoice r;
  auto best = [&](bool wide) {
    int sel = n0;
    bound_type s_best = 0;
    for(int i = 0; i < n0; ++i) {
      const auto& dom = st[i];
      const bool ok = wide ? uass::splittable(dom, S.epsilon) : uass::in_epsilon_box(dom, S.epsilon);
      if(!ok) { continue; }
      if(uses_input_order_split(S.var_order)) { return i; }
      const bound_type s = order_score(S.var_order, dom);
      if(sel == n0 || s > s_best) { sel = i; s_best = s; }
    }
    return sel;
  };
  auto pt = [](bound_type p) { return local_itv(LB2(p), UB2(p)); };
  const int v = best(true);
  if(v < n0) {
    const bound_type lb = st[v].lb().value(), ub = st[v].ub().value(), mid = battery::midpoint(lb, ub);
    r.var = v;
    r.num = 2;
    r.c[0] = local_itv(LB2(lb), UB2(mid));
    r.c[1] = local_itv(LB2(mid), UB2(ub));
    if(S.val_order == LO::REVERSE_SPLIT) { std::swap(r.c[0], r.c[1]); }
    return r;
  }
  if(uses_input_order_split(S.var_order)) { return r; }
  r.under = true;
  if(S.val_order == LO::SPLIT) {
    bool any = false;
    for(int k = 0; k < n0; ++k) {
      const auto& dom = st[k];
      if(is_finite_dom(dom) && dom.lb().value() != dom.ub().value()) {
        any = true;
        st.embed(k, pt(battery::midpoint(dom.lb().value(), dom.ub().value())));
      }
    }
    if(any) {
      r.var = 0;
      r.num = 1;
      r.c[0] = local_itv(LB2(st[0].lb().value()), UB2(st[0].ub().value()));
    }
    return r;
  }
  const int w = best(false);
  if(w == n0) { return r; }
  const bound_type lb = st[w].lb().value(), ub = st[w].ub().value(), mid = battery::midpoint(lb, ub);
  r.var = w;
  switch(S.val_order) {
    case LO::LB_SPLIT: r.num = 1; r.c[0] = pt(lb); break;
    case LO::UB_SPLIT: r.num = 1; r.c[0] = pt(ub); break;
    case LO::MID_SPLIT: r.num = 1; r.c[0] = pt(mid); break;
    case LO::MID_LB_SPLIT: r.num = 2; r.c[0] = pt(mid); r.c[1] = pt(lb); break;
    case LO::MID_UB_SPLIT: r.num = 2; r.c[0] = pt(mid); r.c[1] = pt(ub); break;
    default: assert(false);
  }
  return r;
}

#endif
