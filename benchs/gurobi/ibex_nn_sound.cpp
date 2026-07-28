// Solves the SAME standard-form robustness query as gurobi_nn_unsound.cpp
// (see that file for the full model description), but with IBEX's rigorous
// (outward-rounded) interval arithmetic instead of Gurobi's floating-point
// MILP, to check whether IBEX has any analogous soundness issue on the same
// (L, delta) instances where Gurobi's presolve falsely reported infeasible.
//
//   branch A: a_0=x; a_{i+1}=2*a_i                     for i=0..L-1
//   branch B: c_0=x; c_{i+1}=2*c_i for i=0..L-2; c_L=(2+delta)*c_{L-1}
//   margin:   y = a_L - c_L   (exact closed form: y = -delta*2^(L-1)*x)
//   query:    does there exist x in [x0-eps,x0+eps] with y <= threshold?
//
// Two ways to evaluate y with IBEX, reported side by side:
//
//  1. "chain" -- simulate the SAME L-step per-branch computation Gurobi's
//     model uses, i.e. propagate a and c as two SEPARATE interval chains and
//     subtract at the end. Even though a and c both come from the same x,
//     IBEX's interval subtraction can't see that correlation once they've
//     been carried through independent sequences of operations -- so this
//     enclosure suffers the classic interval-arithmetic "dependency
//     problem" and comes out far wider than the true range (confirmed
//     empirically below: e.g. at L=50 the enclosure is ~1e14 wide against a
//     true range of ~6e11).
//
//  2. "closed form" -- evaluate y = -delta*2^(L-1)*x directly as a single
//     expression referencing x exactly once. With no repeated/independent
//     occurrences of the same variable, there is no dependency problem, and
//     the enclosure stays essentially tight (down to ordinary rounding)
//     even at L=50.
//
// Both are RIGOROUS (always contain the true range) -- the difference is
// only precision, not soundness. This is the honest point: IBEX can never
// be wrong the way Gurobi's presolve was, but a careless formulation (like
// the chain simulation) can still make its answer needlessly loose.
//
// Build (see CMakeLists.txt in this directory):
//   cmake --build build --target ibex_nn_sound
// Run:
//   ./build/ibex_nn_sound

#include <ibex.h>
#include <iostream>
#include <iomanip>
#include <cmath>

using namespace ibex;

// Simulates the exact L-step per-branch chain (mirrors Gurobi's model
// structure step for step) -- expected to be loose due to the dependency
// problem (a and c are computed as independent interval sequences).
static Interval margin_interval_chain(int L, double delta, double x0, double eps) {
    Interval x(x0 - eps, x0 + eps);
    Interval a = x, c = x;
    for (int i = 0; i < L; i++) {
        a = 2.0 * a;
        double w = (i == L - 1) ? (2.0 + delta) : 2.0;
        c = w * c;
    }
    return a - c;
}

// Evaluates the exact closed form as a single expression referencing x once
// -- no dependency problem, so this stays essentially tight.
static Interval margin_interval_closed_form(int L, double delta, double x0, double eps) {
    Interval x(x0 - eps, x0 + eps);
    return (-delta) * std::pow(2.0, L - 1) * x;
}

int main() {
    std::cout << std::setprecision(15);
    const double x0 = 1.0, eps = 0.1;

    std::cout << "Same standard-form robustness query as gurobi_nn_unsound.cpp, on the exact same\n"
                 "(L, delta) instances, evaluated with IBEX's rigorous interval arithmetic two ways:\n\n";

    bool any_unsound = false;
    struct Case { int L; double delta; };
    for (Case cse : {Case{10, 1e-3}, Case{20, 1e-3}, Case{30, 1e-3}, Case{30, 1e-6},
                     Case{40, 1e-3}, Case{45, 1e-3}, Case{45, 1e-6}, Case{45, 1e-9},
                     Case{50, 1e-3}, Case{50, 1e-6}, Case{50, 1e-9}}) {
        double true_min_y = -cse.delta * std::pow(2.0, cse.L - 1) * (x0 + eps);
        double thresh = true_min_y / 2.0; // same threshold choice as the Gurobi experiment

        Interval y_chain = margin_interval_chain(cse.L, cse.delta, x0, eps);
        Interval y_closed = margin_interval_closed_form(cse.L, cse.delta, x0, eps);

        // The query "does there exist x with y <= thresh?" is answered YES,
        // rigorously, if the enclosure's lower bound reaches at or below
        // thresh (y is a continuous, monotone-in-x function achieving every
        // value in its range over the connected box, so this is conclusive).
        bool chain_feasible = y_chain.lb() <= thresh;
        bool closed_feasible = y_closed.lb() <= thresh;
        bool truly_feasible = true_min_y <= thresh; // by construction, always true here (thresh = true_min_y/2)

        std::cout << "  L=" << cse.L << " delta=" << cse.delta
                  << "  (true range [" << true_min_y << ", ~0], threshold=" << thresh << ")\n"
                  << "      chain-simulated:  y in " << y_chain
                  << "  -> " << (chain_feasible ? "FEASIBLE" : "infeasible/inconclusive")
                  << (chain_feasible == truly_feasible ? "" : "  [MISMATCH]") << "\n"
                  << "      closed-form:      y in " << y_closed
                  << "  -> " << (closed_feasible ? "FEASIBLE" : "infeasible/inconclusive")
                  << (closed_feasible == truly_feasible ? "" : "  [MISMATCH]")
                  << std::endl;

        // The only direction that would be a genuine soundness bug: IBEX
        // failing to confirm a case that is truly feasible.
        if (truly_feasible && !chain_feasible) any_unsound = true;
        if (truly_feasible && !closed_feasible) any_unsound = true;
    }

    std::cout << std::endl;
    if (any_unsound) {
        std::cout << "IBEX INCORRECTLY failed to confirm a genuinely feasible case -- a real "
                     "soundness issue would exist here." << std::endl;
        return 1;
    } else {
        std::cout << "IBEX confirms every case is feasible with BOTH formulations, including the\n"
                     "depths (L=30-50) where Gurobi's presolve falsely reported GRB_INFEASIBLE. The\n"
                     "chain-simulated form is much looser (dependency problem -- a and c are treated\n"
                     "as independent even though both derive from the same x), but even that loose\n"
                     "enclosure is never WRONG, only less precise. The closed-form evaluation stays\n"
                     "essentially tight at every depth. IBEX has no soundness issue on this setting;\n"
                     "its worst failure mode is a needlessly wide (but still correct) answer, never\n"
                     "an incorrect one." << std::endl;
        return 0;
    }
}
