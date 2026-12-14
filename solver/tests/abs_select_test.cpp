// Copyright 2026 Yi-Nung Tsao
//
// Host test of the choice of the input of `-jet_var_select` (`include/jet_abs.hpp`, `abs::select`):
//   1. a worked example of the adaptive bisection strategy of Granvilliers (CP 2012), with the standard
//      deviation and the coefficient of variation, and the ends of the scale of beta (beta = 0: the maximum
//      smear; a huge beta: round-robin over all the candidates);
//   2. maxdom, rr and smear, the candidate mask and `start`;
//   3. alpha = 1 always selects a maximum of the smear, even when s_l + (s_u - s_l) rounds above s_u;
//   4. random checks against a direct transcription of Sect. 3.2 of the paper;
//   5. `dive_bisections`.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   g++ -std=c++20 -O1 -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -I../cuda-battery/include -I../lala-core/include
//     -I../lala-interval/include -I../lala-power/include tests/abs_select_test.cpp -o abs_select_test

#include <cstdio>
#include <cmath>
#include <random>
#include <vector>
#include "jet_abs.hpp"

using namespace jet;

static int failures = 0;
static void check(bool ok, const char* what) {
  printf("  [%s] %s\n", ok ? "ok" : "FAILED", what);
  failures += !ok;
}

static int run(int mode, double beta, int psi, const std::vector<double>& s, const std::vector<int>& count,
  const std::vector<double>& width, const std::vector<bool>& cand, int start = 0, abs::Info* info = nullptr)
{
  const int n = static_cast<int>(s.size());
  return abs::select(mode, beta, psi, n, start,
    [&](int k) { return static_cast<bool>(cand[k]); },
    [&](int k) { return width[k]; },
    [&](int k) { return s[k]; },
    [&](int k) { return count[k]; }, info);
}

int main() {
  /** 1. The worked example: s = (1, 10, 9, 2, 8), counts (0, 3, 1, 0, 1). Mean 6, variance 50 - 36 = 14,
   * standard deviation 3.742; beta = 0.5: alpha = 1 / (1 + 1.871) = 0.348, S = 1 + 0.348 * 9 = 4.13,
   * RCL = {1, 2, 4} (smear 10, 9, 8), fewest bisections: 2 and 4 (once), highest smear: 2. */
  const std::vector<double> s{1, 10, 9, 2, 8}, w{0.5, 0.1, 0.3, 0.9, 0.2};
  const std::vector<int> c{0, 3, 1, 0, 1};
  const std::vector<bool> all(5, true);
  printf("1. worked example\n");
  abs::Info info;
  check(run(JET_VAR_ABS, 0.5, ABS_PSI_STD, s, c, w, all, 0, &info) == 2, "abs, std, beta 0.5: input 2");
  check(info.candidates == 5 && info.rcl == 3, "5 candidates, RCL of 3");
  check(std::fabs(info.stdev - std::sqrt(14.0)) < 1e-12 && std::fabs(info.alpha - 1.0 / (1.0 + 0.5 * std::sqrt(14.0))) < 1e-12, "standard deviation and alpha");
  /** cv: psi = 3.742 / 6 = 0.624, alpha = 1 / 1.312 = 0.762, S = 7.86: the same RCL. */
  check(run(JET_VAR_ABS, 0.5, ABS_PSI_CV, s, c, w, all, 0, &info) == 2 && info.rcl == 3, "abs, cv, beta 0.5: input 2, RCL of 3");
  check(std::fabs(info.psi - std::sqrt(14.0) / 6.0) < 1e-12, "coefficient of variation");
  check(run(JET_VAR_ABS, 0.0, ABS_PSI_STD, s, c, w, all, 0, &info) == 1 && info.rcl == 1, "beta 0: alpha 1, the maximum smear (input 1)");
  /** A huge beta: alpha ~ 0 but positive, so S is just above s_l: the RCL is all the candidates but the
   * one of the lowest smear (input 0, s = 1); fewest bisections: input 3 (never). */
  check(run(JET_VAR_ABS, 1e12, ABS_PSI_STD, s, c, w, all, 0, &info) == 3 && info.rcl == 4, "huge beta: round-robin over all but the lowest smear (input 3)");

  printf("2. maxdom, rr, smear, the mask and start\n");
  check(run(JET_VAR_MAXDOM, 0.5, ABS_PSI_STD, s, c, w, all) == 3, "maxdom: the widest (input 3)");
  check(run(JET_VAR_RR, 0.5, ABS_PSI_STD, s, c, w, all) == 0, "rr: the fewest bisections, then the lowest index (input 0)");
  check(run(JET_VAR_SMEAR, 0.5, ABS_PSI_STD, s, c, w, all) == 1, "smear: the maximum smear (input 1)");
  std::vector<bool> mask{true, false, true, true, true};
  check(run(JET_VAR_SMEAR, 0.5, ABS_PSI_STD, s, c, w, mask) == 2, "smear without input 1: input 2");
  check(run(JET_VAR_RR, 0.5, ABS_PSI_STD, s, c, w, all, 1) == 3, "rr from start 1: input 3");
  check(run(JET_VAR_ABS, 0.5, ABS_PSI_STD, s, c, w, std::vector<bool>(5, false)) == 5, "no candidate: n0");
  /** Equal smear values: s_u = s_l, the RCL is all the candidates, round-robin. */
  check(run(JET_VAR_ABS, 0.5, ABS_PSI_STD, {3, 3, 3}, {2, 1, 1}, {1, 1, 1}, {true, true, true}) == 1, "equal smear: round-robin (input 1)");
  check(run(JET_VAR_SMEAR, 0.5, ABS_PSI_STD, {3, 3, 3}, {2, 1, 1}, {1, 1, 1}, {true, true, true}) == 0, "equal smear, smear: the lowest index");

  printf("3. alpha = 1 keeps the maximum in the RCL\n");
  {
    /** `select` clamps the threshold to s_u, in case s_l + (s_u - s_l) rounds above it (no such pair was
     * found among these, but the clamp costs nothing). */
    std::mt19937 rng(3);
    std::uniform_real_distribution<double> u(0, 1);
    long above = 0, wrong = 0;
    for(int t = 0; t < 200000; ++t) {
      const double a = u(rng), b = a + u(rng) * std::pow(10.0, -(int)(rng() % 12));
      above += a + (b - a) > b;
      const int k = run(JET_VAR_ABS, 0.0, ABS_PSI_STD, {a, b}, {1, 0}, {1, 1}, {true, true});
      wrong += (b > a) ? k != 1 : false;
    }
    printf("  %ld of 200000 pairs where s_l + (s_u - s_l) > s_u\n", above);
    check(wrong == 0, "beta 0 selects the maximum smear for 200000 random pairs");
  }

  printf("4. random checks against the definition (Sect. 3.2)\n");
  {
    std::mt19937 rng(5);
    std::uniform_real_distribution<double> u(0, 1);
    long wrong = 0, cases = 0;
    for(int t = 0; t < 20000; ++t) {
      const int n = 1 + (int)(rng() % 9);
      std::vector<double> sv(n), wv(n);
      std::vector<int> cv(n);
      std::vector<bool> cand(n);
      for(int k = 0; k < n; ++k) {
        sv[k] = (rng() % 4 == 0) ? std::floor(u(rng) * 3) : u(rng) * 10;
        wv[k] = u(rng);
        cv[k] = (int)(rng() % 4);
        cand[k] = rng() % 5 != 0;
      }
      const double beta = (rng() % 3 == 0) ? 0.0 : u(rng) * 4;
      const int psi = (int)(rng() % 2);
      /** The definition. */
      std::vector<int> L;
      for(int k = 0; k < n; ++k) { if(cand[k]) { L.push_back(k); } }
      int expect = n;
      if(!L.empty()) {
        double sl = sv[L[0]], su = sv[L[0]], mean = 0;
        for(int k : L) { sl = std::min(sl, sv[k]); su = std::max(su, sv[k]); mean += sv[k]; }
        mean /= L.size();
        double var = 0;
        for(int k : L) { var += (sv[k] - mean) * (sv[k] - mean); }
        var /= L.size();
        const double sd = std::sqrt(var);
        const double p = psi == ABS_PSI_CV ? (mean > 0 ? sd / mean : 0) : sd;
        const double alpha = 1.0 / (1.0 + beta * p);
        const double S = std::min(su, sl + alpha * (su - sl));
        for(int k : L) {
          if(sv[k] < S - 1e-12 * (1 + std::fabs(S))) { continue; }
          if(expect == n || cv[k] < cv[expect] || (cv[k] == cv[expect] && sv[k] > sv[expect])) { expect = k; }
        }
      }
      ++cases;
      const int got = run(JET_VAR_ABS, beta, psi, sv, cv, wv, cand);
      /** The variance is computed differently (one pass in select): a candidate exactly at the threshold
       * may differ; accept a choice of the same count and smear. */
      const bool same = got == expect || (got < n && expect < n && cv[got] == cv[expect] && sv[got] == sv[expect]);
      if(!same) {
        bool at_threshold = false;
        if(got < n && expect < n) { at_threshold = true; }
        if(!at_threshold || wrong < 3) { printf("  case %d: got %d, expected %d\n", t, got, expect); }
        ++wrong;
      }
    }
    printf("  %ld cases, %ld different\n", cases, wrong);
    check(wrong == 0, "the same choice as the definition");
  }

  printf("5. dive_bisections\n");
  check(abs::dive_bisections(1.0, 0.25) == 2, "1 -> 0.25: 2");
  check(abs::dive_bisections(1.0, 0.3) == 2, "1 -> 0.3: round(1.74) = 2");
  check(abs::dive_bisections(1.0, 0.75) == 0, "1 -> 0.75: round(0.42) = 0");
  check(abs::dive_bisections(1.0, 1.0) == 0 && abs::dive_bisections(1.0, 0.0) == 0 && abs::dive_bisections(INFINITY, 1.0) == 0, "undefined: 0");

  printf("%s\n", failures == 0 ? "all checks passed" : "SOME CHECKS FAILED");
  return failures != 0;
}
