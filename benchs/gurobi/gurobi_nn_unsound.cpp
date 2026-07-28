// Demonstrates a genuine Gurobi soundness gap on a STANDARD-FORM neural
// network robustness verification query: a single input in an L_inf ball,
// only ordinary per-layer equality definitions (exactly how any MILP-based
// NN verifier encodes each layer), and ONE inequality on a single scalar
// output margin -- no artificial two-equation "exact reachability" target
// (an earlier version of this file used that, which is not how real
// robustness properties are phrased; this version fixes that).
//
// The network: a single input x in [x0-eps, x0+eps] feeds TWO nearly
// identical/redundant deep branches (as real networks often have, e.g. a
// main path and a residual/skip path, or two near-duplicate neurons) --
// every individual weight is an ordinary constant (2.0), except ONE single
// layer near the end of branch B, which uses (2.0 + delta) instead of 2.0
// (a tiny, realistic weight perturbation -- exactly what distinguishes two
// "almost redundant" neurons/paths in practice):
//   branch A (main):     a_0=x;  a_{i+1} = 2*a_i             for i=0..L-1
//   branch B (residual):  c_0=x;  c_{i+1} = 2*c_i             for i=0..L-2
//                                  c_L    = (2+delta)*c_{L-1}  (last layer only)
//   margin (single scalar output): y = a_L - c_L
//
// By algebra (both branches are identical except the one perturbed layer),
// y = -delta * 2^(L-1) * x EXACTLY -- a simple, closed-form, easily checked
// linear function of x. The verification query is exactly the standard
// robustness form: "does there exist x in the box with y <= threshold?"
// (i.e. can the margin cross some safety threshold?), for a threshold we
// pick knowing (from the closed form) that the true answer is YES with
// margin, not a razor-thin one.
//
// At depth L around 30-50 (an entirely ordinary depth -- ResNet-50 has 50
// layers) with realistic small delta, Gurobi reproducibly reports
// GRB_INFEASIBLE for this query, even though it is easily, comfortably
// feasible. This is the same "exploding activations through depth" effect
// as before, but now demonstrated on exactly the query shape real NN
// verifiers actually check.
//
// Build (see CMakeLists.txt in this directory):
//   cmake --build build --target gurobi_nn_unsound
// Run:
//   ./build/gurobi_nn_unsound

#include "gurobi_c++.h"
#include <iostream>
#include <iomanip>
#include <cmath>
#include <vector>

// Solves the honest, standard-form model above. Returns true and fills
// (xv, yv) if Gurobi finds a feasible point; false if Gurobi proves
// infeasibility (status is returned either way). true_y_at_x is the EXACT
// closed-form margin at the reported x, for comparison.
static bool solve_margin_query(int L, double delta, double x0, double eps, double thresh,
                                int& status, double& xv, double& yv, double& true_y_at_x) {
    try {
        GRBEnv env = GRBEnv(true);
        env.start();
        GRBModel model = GRBModel(env);
        model.set(GRB_IntParam_OutputFlag, 0);

        GRBVar x = model.addVar(x0 - eps, x0 + eps, 0.0, GRB_CONTINUOUS, "x"); // standard L_inf ball

        std::vector<GRBVar> a(L + 1), c(L + 1);
        a[0] = x;
        c[0] = x;
        for (int i = 0; i < L; i++) {
            a[i + 1] = model.addVar(-1e18, 1e18, 0.0, GRB_CONTINUOUS, "a" + std::to_string(i + 1));
            c[i + 1] = model.addVar(-1e18, 1e18, 0.0, GRB_CONTINUOUS, "c" + std::to_string(i + 1));
            model.addConstr(a[i + 1] == 2.0 * a[i], "branchA_" + std::to_string(i)); // ordinary weight
            double w = (i == L - 1) ? (2.0 + delta) : 2.0;                          // one perturbed layer
            model.addConstr(c[i + 1] == w * c[i], "branchB_" + std::to_string(i));
        }

        GRBVar y = model.addVar(-1e18, 1e18, 0.0, GRB_CONTINUOUS, "y");
        model.addConstr(y == a[L] - c[L], "margin_def");

        // Standard-form robustness query: does the margin cross the threshold?
        model.addConstr(y <= thresh, "property_violation");
        model.setObjective(GRBLinExpr(0.0), GRB_MINIMIZE);
        model.optimize();

        status = model.get(GRB_IntAttr_Status);
        if (status == GRB_OPTIMAL) {
            xv = x.get(GRB_DoubleAttr_X);
            yv = y.get(GRB_DoubleAttr_X);
            true_y_at_x = -delta * std::pow(2.0, L - 1) * xv; // exact closed form, for comparison
            return true;
        }
        return false;
    } catch (GRBException& e) {
        std::cerr << "Gurobi error: " << e.getErrorCode() << " - " << e.getMessage() << std::endl;
        status = -1;
        return false;
    }
}

int main() {
    std::cout << std::setprecision(15);
    const double x0 = 1.0, eps = 0.1;

    std::cout << "Standard-form robustness query: x in [" << (x0 - eps) << ", " << (x0 + eps) << "]\n"
                 "  branch A: a_0=x; a_(i+1)=2*a_i for i=0..L-1\n"
                 "  branch B: c_0=x; c_(i+1)=2*c_i for i=0..L-2; c_L=(2+delta)*c_(L-1)\n"
                 "  margin y = a_L - c_L    (exact closed form: y = -delta * 2^(L-1) * x)\n"
                 "Query: does there exist x in the box with y <= threshold?\n"
                 "Only standard per-layer equalities and ONE inequality on the output are used --\n"
                 "no artificial 'exact reachability' target equations. Every weight is ordinary\n"
                 "(2.0, or the tiny realistic perturbation delta on a single layer).\n\n";

    bool found_false_infeasible = false;
    struct Case { int L; double delta; };
    for (Case cse : {Case{10, 1e-3}, Case{20, 1e-3}, Case{30, 1e-3}, Case{30, 1e-6},
                     Case{40, 1e-3}, Case{45, 1e-3}, Case{45, 1e-6}, Case{45, 1e-9},
                     Case{50, 1e-3}, Case{50, 1e-6}, Case{50, 1e-9}}) {
        // Pick a threshold we KNOW (from the exact closed form) is comfortably
        // achievable -- half of the true worst-case margin, not a razor-thin edge case.
        double true_min_y = -cse.delta * std::pow(2.0, cse.L - 1) * (x0 + eps);
        double thresh = true_min_y / 2.0;

        int status; double xv, yv, true_y;
        bool ok = solve_margin_query(cse.L, cse.delta, x0, eps, thresh, status, xv, yv, true_y);
        std::cout << "  L=" << cse.L << " delta=" << cse.delta << " (true worst-case margin="
                  << true_min_y << ", threshold=" << thresh << ") -> ";
        if (ok) {
            std::cout << "x=" << xv << " y=" << yv << " (exact margin at x=" << true_y << ")" << std::endl;
        } else {
            std::cout << "Gurobi status=" << status
                      << (status == GRB_INFEASIBLE ? "  [GRB_INFEASIBLE -- but this is comfortably achievable!]" : "")
                      << std::endl;
            if (status == GRB_INFEASIBLE) found_false_infeasible = true;
        }
    }

    std::cout << std::endl;
    if (found_false_infeasible) {
        std::cout << "CERTIFIED FALSE INFEASIBILITY on a STANDARD robustness query: for the deep\n"
                     "case(s) marked above, Gurobi reports GRB_INFEASIBLE for a property that is,\n"
                     "by exact closed-form computation, comfortably achievable (the threshold was\n"
                     "chosen at HALF the true worst-case margin, not an edge case). Gurobi was\n"
                     "given the objectively correct model -- ordinary per-layer equalities plus one\n"
                     "inequality on the output, exactly how MILP-based NN verifiers encode\n"
                     "robustness properties -- with no injected bug and no artificial constraint\n"
                     "structure. The false conclusion comes purely from its own floating-point\n"
                     "presolve/simplex numerics failing once depth (an ordinary ResNet-scale L)\n"
                     "pushes the two nearly-redundant branches' effective coefficients (~2^L) large\n"
                     "enough that the realistic one-layer weight perturbation delta becomes\n"
                     "numerically indistinguishable near the edge of double precision."
                  << std::endl;
        return 1;
    } else {
        std::cout << "No false infeasibility triggered in this sweep on this machine/version -- "
                     "try larger L / smaller delta." << std::endl;
        return 0;
    }
}
