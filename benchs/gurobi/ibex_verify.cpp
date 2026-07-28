// Verify Gurobi's candidate solution to the Kin1 trigonometric system against
// IBEX's rigorously verified solution set.
//
// benchs/solver/non-polynom/Kin1.bch is the exact same system Kin1() in
// gurobi_unsound.cpp encodes (domain t_i in [0, 2*pi], same six equations).
// Running `ibexsolve -i Kin1.cov -s Kin1.bch` on it reports 16 solution boxes
// with zero unknown/pending boxes -- i.e. IBEX has PROVEN this is the
// complete, exhaustive list of real solutions to the exact system over the
// whole domain (each box's interval bounds are itself a rigorous enclosure,
// certified via interval Newton / existence tests, not an approximation).
//
// gurobi_unsound.cpp's Kin1() model does NOT solve this exact system: Gurobi
// approximates sin/cos via addGenConstrSin/addGenConstrCos (a piecewise-linear
// function bounded only by GRB_DoubleParam_FuncPieceError = 1e-5) and only
// enforces "== 0" up to its own feasibility tolerance (default 1e-6). Its
// MINLP search is also non-deterministic across runs.
//
// This program re-solves the same Kin1 model with Gurobi (a faithful copy of
// Kin1() -- gurobi_unsound.cpp itself is untouched), then checks the
// resulting t1..t6 point against IBEX's 16 certified boxes (below, taken
// verbatim from the ibexsolve run described above, widened by Gurobi's own
// feasibility tolerance to be maximally fair to Gurobi). If the point falls
// inside none of them, IBEX has proven no real solution exists there --
// Gurobi's reported "optimal" solution is certified UNSOUND.
//
// Build (see CMakeLists.txt in this directory):
//   cmake --build build --target ibex_verify
// Run:
//   ./build/ibex_verify

#include "gurobi_c++.h"
#include <ibex.h>
#include <iostream>
#include <iomanip>
#include <array>
#include <vector>
#include <cmath>

using ibex::Interval;

// The 16 solution boxes reported by:
//   ibexsolve -i Kin1.cov -s benchs/solver/non-polynom/Kin1.bch
// Each row is [t1_lb, t1_ub, t2_lb, t2_ub, ..., t6_lb, t6_ub].
static const double SOLUTION_BOXES[16][12] = {
    {0.3999964622870867, 0.3999964622870879, 0.819005889921108,  0.8190058899211153, 0.5248244466038379, 0.5248244466038482, 0.8892127949306641, 0.8892127949306762, 1.740964286078056,  1.740964286078067,  1.42521254487548,   1.425212544875485},
    {0.3999964622870867, 0.3999964622870879, 0.819005889921108,  0.8190058899211153, 0.5248244466038379, 0.5248244466038482, 0.8892127949306641, 0.8892127949306762, 1.740964286078056,  1.740964286078067,  4.942995664589703,  4.942995664589707},
    {0.3999964622870867, 0.399996462287088,  0.6129207675465419, 0.6129207675465481, 0.9415613644014797, 0.9415613644014893, 0.6781673845050862, 0.6781673845050954, 1.74943577165616,   1.749435771656169,  1.453452880250278,  1.453452880250282},
    {0.3999964622870868, 0.399996462287088,  0.6129207675465422, 0.6129207675465482, 0.9415613644014789, 0.9415613644014891, 0.678167384505086,  0.678167384505096,  1.74943577165616,   1.749435771656169,  4.969461380383855,  4.96946138038386},
    {0.3999964622870867, 0.3999964622870881, 0.6765935545130893, 0.6765935545131154, 0.6534134057769346, 0.6534134057769788, 1.067251706174918,  1.067251706174933,  1.216809870547188,  1.216809870547202,  1.229698091346904,  1.229698091346918},
    {0.3999964622870867, 0.3999964622870881, 0.6765935545130893, 0.6765935545131154, 0.6534134057769346, 0.6534134057769788, 1.067251706174918,  1.067251706174933,  1.216809870547188,  1.216809870547202,  4.766319368425274,  4.766319368425288},
    {0.3999964622870867, 0.3999964622870879, 0.5999544444996022, 0.5999544444996207, 0.8000679473590811, 0.8000679473591224, 1.000013946504022,  1.00001394650405,   1.19990550714456,   1.199905507144566,  1.201808761530408,  1.201808761530416},
    {0.3999964622870867, 0.3999964622870879, 0.5999544444996022, 0.5999544444996207, 0.8000679473590811, 0.8000679473591224, 1.000013946504022,  1.00001394650405,   1.19990550714456,   1.199905507144566,  4.735386445904938,  4.735386445904946},
    {3.541589115876879,  3.541589115876882,  2.541638209090173,  2.541638209090193,  2.341524706230667,  2.341524706230711,  2.141578707085744,  2.141578707085774,  1.941687146445227,  1.941687146445233,  1.593793792315144,  1.593793792315152},
    {3.541589115876879,  3.541589115876882,  2.541638209090173,  2.541638209090192,  2.341524706230669,  2.341524706230711,  2.141578707085744,  2.141578707085773,  1.941687146445227,  1.941687146445233,  4.343401415120201,  4.34340141512021},
    {3.541589115876879,  3.541589115876882,  2.528671886043245,  2.528671886043252,  2.200031289188304,  2.200031289188314,  2.463425269084697,  2.463425269084707,  1.392156881933624,  1.392156881933633,  1.827868726794062,  1.827868726794066},
    {3.541589115876879,  3.541589115876882,  2.528671886043245,  2.528671886043252,  2.200031289188303,  2.200031289188315,  2.463425269084697,  2.463425269084708,  1.392156881933624,  1.392156881933633,  4.595045533840071,  4.595045533840076},
    {3.541589115876879,  3.541589115876882,  2.464999099076677,  2.464999099076703,  2.488179247812818,  2.48817924781286,   2.07434094741486,   2.074340947414874,  1.924782783042591,  1.924782783042604,  1.624726714835482,  1.624726714835495},
    {3.541589115876879,  3.541589115876882,  2.464999099076677,  2.464999099076703,  2.488179247812818,  2.48817924781286,   2.07434094741486,   2.074340947414874,  1.924782783042591,  1.924782783042604,  4.371290744936699,  4.371290744936712},
    {3.541589115876879,  3.541589115876882,  2.322586763668677,  2.322586763668685,  2.616768206985946,  2.616768206985956,  2.252379858659117,  2.252379858659129,  1.400628367511728,  1.400628367511737,  1.80140301099991,   1.801403010999913},
    {3.541589115876879,  3.541589115876882,  2.322586763668678,  2.322586763668685,  2.616768206985946,  2.616768206985956,  2.252379858659117,  2.252379858659128,  1.400628367511727,  1.400628367511736,  4.566805198465273,  4.566805198465278},
};

// Solves the same Kin1 model as gurobi_unsound.cpp's Kin1(), and returns the
// t1..t6 values Gurobi reports (index 0 unused, t[1..6] filled). Returns
// false if Gurobi did not report GRB_OPTIMAL.
static bool solve_kin1(std::array<double, 7>& t_val, std::array<double, 7>& ct_val, std::array<double, 7>& st_val,
                        double func_piece_error, double feas_tol_param, int func_pieces = 0) {
    const double pi = 3.141592653589793;
    try {
        GRBEnv env = GRBEnv(true);
        env.start();
        GRBModel model = GRBModel(env);
        model.set(GRB_StringAttr_ModelName, "IBEX_Trig_System");

        std::vector<GRBVar> t(7), ct(7), st(7);
        for (int i = 1; i <= 6; i++) {
            t[i] = model.addVar(0.0, 2.0 * pi, 0.0, GRB_CONTINUOUS, "t" + std::to_string(i));
            ct[i] = model.addVar(-1.0, 1.0, 0.0, GRB_CONTINUOUS, "ct" + std::to_string(i));
            st[i] = model.addVar(-1.0, 1.0, 0.0, GRB_CONTINUOUS, "st" + std::to_string(i));
            model.addGenConstrCos(t[i], ct[i], "cos_t" + std::to_string(i));
            model.addGenConstrSin(t[i], st[i], "sin_t" + std::to_string(i));
        }

        auto mul = [&](GRBVar a, GRBVar b) {
            GRBVar res = model.addVar(-1.0, 1.0, 0.0, GRB_CONTINUOUS, "");
            model.addQConstr(res == a * b);
            return res;
        };

        GRBVar st2st6 = mul(st[2], st[6]);
        GRBVar st3st6 = mul(st[3], st[6]);
        GRBVar st4st6 = mul(st[4], st[6]);
        model.addConstr(-0.4077 + mul(ct[2], ct[6]) + mul(ct[3], ct[6]) + mul(ct[4], ct[6])
                        + mul(ct[5], st2st6) - mul(ct[5], st3st6) - mul(ct[5], st4st6) == 0);

        GRBVar ct1st5 = mul(ct[1], st[5]);
        model.addConstr(-1.9115 + mul(ct[5], st[1]) + mul(ct1st5, ct[2]) + mul(ct1st5, ct[3]) + mul(ct1st5, ct[4]) == 0);

        model.addConstr(-1.9791 + mul(st[2], st[5]) + mul(st[3], st[5]) + mul(st[4], st[5]) == 0);

        model.addConstr(-4.0616 + 3*mul(ct[1], ct[2]) + 2*mul(ct[1], ct[3]) + mul(ct[1], ct[4]) == 0);

        model.addConstr(-1.7172 + 3*mul(ct[2], st[1]) + 2*mul(ct[3], st[1]) + mul(ct[4], st[1]) == 0);

        model.addConstr(-3.9701 + 3*st[2] + 2*st[3] + st[4] == 0);

        model.set(GRB_IntParam_NonConvex, 2);
        model.set(GRB_DoubleParam_FuncPieceError, func_piece_error);
        model.set(GRB_DoubleParam_FeasibilityTol, feas_tol_param);
        if (func_pieces > 0) {
            // Force a small FIXED number of pieces over the whole domain
            // (FuncPieces > 0 means "use exactly this many equal-width
            // pieces", ignoring FuncPieceError entirely) -- a much coarser,
            // more adversarial approximation of sin/cos than the adaptive
            // error-bounded default. FuncNonlinear=0 additionally forces
            // Gurobi to treat Sin/Cos as genuinely piecewise-linear (no
            // adaptive spatial-branching refinement toward the true
            // nonlinear function), so the coarseness actually sticks.
            model.set(GRB_IntParam_FuncPieces, func_pieces);
            model.set(GRB_IntParam_FuncNonlinear, 0);
        }
        model.optimize();

        if (model.get(GRB_IntAttr_Status) != GRB_OPTIMAL) {
            std::cerr << "Gurobi did not report GRB_OPTIMAL (status="
                      << model.get(GRB_IntAttr_Status) << ")" << std::endl;
            return false;
        }
        for (int i = 1; i <= 6; i++) {
            t_val[i] = t[i].get(GRB_DoubleAttr_X);   // exact in-memory double, no text round-trip
            ct_val[i] = ct[i].get(GRB_DoubleAttr_X); // Gurobi's own approximate cos(t[i])
            st_val[i] = st[i].get(GRB_DoubleAttr_X); // Gurobi's own approximate sin(t[i])
        }
        return true;
    } catch (GRBException& e) {
        std::cerr << "Error code: " << e.getErrorCode() << " - " << e.getMessage() << std::endl;
        return false;
    }
}

// Is `val` inside [lb - tol, ub + tol]? (widened generously in Gurobi's favor)
static bool in_range(double val, double lb, double ub, double tol) {
    return val >= lb - tol && val <= ub + tol;
}

static bool box_contains(const std::array<double, 7>& t_val, const double box[12], double tol) {
    for (int i = 1; i <= 6; i++) {
        if (!in_range(t_val[i], box[2 * (i - 1)], box[2 * (i - 1) + 1], tol)) return false;
    }
    return true;
}

int main(int argc, char** argv) {
    std::array<double, 7> t_val{}, ct_val{}, st_val{};
    bool have_aux = false; // whether ct_val/st_val were populated by Gurobi (only when we re-solve)
    // Optional: ./ibex_verify --sweep <FuncPieceError> <FeasibilityTol>
    // re-solves Gurobi with the given (loosened) tolerances instead of the
    // defaults, to hunt for a run whose residuals are genuinely large.
    double func_piece_error = 1e-5; // Gurobi's default used in gurobi_unsound.cpp's Kin1()
    double feas_tol = 1e-6;         // Gurobi's default FeasibilityTol

    if (argc == 4 && std::string(argv[1]) == "--sweep") {
        func_piece_error = std::strtod(argv[2], nullptr);
        feas_tol = std::strtod(argv[3], nullptr);
        if (!solve_kin1(t_val, ct_val, st_val, func_piece_error, feas_tol)) {
            std::cerr << "Could not obtain a Gurobi solution to verify." << std::endl;
            return 2;
        }
        have_aux = true;
    } else if (argc >= 3 && std::string(argv[1]) == "--sweep-pieces") {
        int func_pieces = std::atoi(argv[2]);
        if (argc == 4) feas_tol = std::strtod(argv[3], nullptr);
        if (!solve_kin1(t_val, ct_val, st_val, func_piece_error, feas_tol, func_pieces)) {
            std::cerr << "Could not obtain a Gurobi solution to verify." << std::endl;
            return 2;
        }
        have_aux = true;
    } else if (argc == 7) {
        // Check a specific point (e.g. copy-pasted from gurobi_unsound's
        // stdout) instead of re-solving with Gurobi.
        for (int i = 1; i <= 6; i++) t_val[i] = std::strtod(argv[i], nullptr);
    } else if (!solve_kin1(t_val, ct_val, st_val, func_piece_error, feas_tol)) {
        std::cerr << "Could not obtain a Gurobi solution to verify." << std::endl;
        return 2;
    } else {
        have_aux = true;
    }

    std::cout << std::setprecision(17);
    std::cout << "Gurobi's Kin1 candidate solution (exact in-memory doubles):\n";
    for (int i = 1; i <= 6; i++) {
        std::cout << "  t" << i << " = " << t_val[i] << "\n";
    }

    if (have_aux) {
        std::cout << "\nChecking Gurobi's own ct[i]/st[i] auxiliary values against the TRUE "
                     "cos(t[i])/sin(t[i]) (via IBEX's rigorous interval sin/cos) -- this is "
                     "where the piecewise-linear approximation error would actually show up:\n";
        bool aux_ok = true;
        for (int i = 1; i <= 6; i++) {
            Interval true_ct = cos(Interval(t_val[i]));
            Interval true_st = sin(Interval(t_val[i]));
            double ct_err = std::min(std::abs(ct_val[i] - true_ct.lb()), std::abs(ct_val[i] - true_ct.ub()));
            double st_err = std::min(std::abs(st_val[i] - true_st.lb()), std::abs(st_val[i] - true_st.ub()));
            bool ok = true_ct.contains(ct_val[i]) || ct_err < feas_tol;
            bool ok2 = true_st.contains(st_val[i]) || st_err < feas_tol;
            std::cout << "  t" << i << ": ct=" << ct_val[i] << " true_cos=" << true_ct
                      << " |err|=" << ct_err << (ok ? "" : "  [MISMATCH]") << "\n";
            std::cout << "       st=" << st_val[i] << " true_sin=" << true_st
                      << " |err|=" << st_err << (ok2 ? "" : "  [MISMATCH]") << "\n";
            aux_ok &= ok && ok2;
        }
        if (!aux_ok) {
            std::cout << "\nAt least one of Gurobi's ct[i]/st[i] values disagrees with the true "
                         "cos/sin of t[i] by more than the feasibility tolerance: Gurobi's t "
                         "vector does NOT actually satisfy the original trigonometric system, "
                         "even though its internal auxiliary-variable equations are self-"
                         "consistent -> CERTIFIED UNSOUND." << std::endl;
            return 1;
        } else {
            std::cout << "\nAll of Gurobi's ct[i]/st[i] values agree with the true cos/sin of "
                         "t[i] within tolerance." << std::endl;
        }
    }

    std::cout << "\nChecking against IBEX's 16 certified solution boxes "
                 "(complete/exhaustive over the domain, from ibexsolve on Kin1.bch)...\n";

    int matched_box = -1;
    for (int b = 0; b < 16; b++) {
        if (box_contains(t_val, SOLUTION_BOXES[b], feas_tol)) {
            matched_box = b + 1;
            break;
        }
    }

    // Always compute the exact residual intervals -- this is the real
    // arbiter of soundness. Box containment (above) is a convenient
    // secondary check, but the boxes are ~1e-11 wide, so a Gurobi point can
    // fall just outside one by an amount far below Gurobi's own promised
    // accuracy (1e-6) without that meaning anything is actually wrong.
    std::array<Interval, 7> t, ct, st;
    for (int i = 1; i <= 6; i++) {
        t[i] = Interval(t_val[i]);
        ct[i] = cos(t[i]);
        st[i] = sin(t[i]);
    }
    Interval eq1 = Interval(-0.4077) + ct[2]*ct[6] + ct[3]*ct[6] + ct[4]*ct[6]
                 + ct[5]*st[2]*st[6] - ct[5]*st[3]*st[6] - ct[5]*st[4]*st[6];
    Interval eq2 = Interval(-1.9115) + ct[5]*st[1] + ct[1]*ct[2]*st[5]
                 + ct[1]*ct[3]*st[5] + ct[1]*ct[4]*st[5];
    Interval eq3 = Interval(-1.9791) + st[2]*st[5] + st[3]*st[5] + st[4]*st[5];
    Interval eq4 = Interval(-4.0616) + 3.0*ct[1]*ct[2] + 2.0*ct[1]*ct[3] + ct[1]*ct[4];
    Interval eq5 = Interval(-1.7172) + 3.0*ct[2]*st[1] + 2.0*ct[3]*st[1] + ct[4]*st[1];
    Interval eq6 = Interval(-3.9701) + 3.0*st[2] + 2.0*st[3] + st[4];
    std::cout << "\nResidual intervals at the point (exact enclosures via IBEX interval sin/cos):\n";
    std::cout << "  Eq1 = " << eq1 << "\n  Eq2 = " << eq2 << "\n  Eq3 = " << eq3
              << "\n  Eq4 = " << eq4 << "\n  Eq5 = " << eq5 << "\n  Eq6 = " << eq6 << std::endl;

    bool residual_ok = eq1.contains(0.0) || (eq1.lb() < feas_tol && eq1.ub() > -feas_tol);
    auto within = [&](const Interval& r) { return r.lb() < feas_tol && r.ub() > -feas_tol; };
    residual_ok = within(eq1) && within(eq2) && within(eq3) && within(eq4) && within(eq5) && within(eq6);

    std::cout << std::endl;
    if (matched_box != -1) {
        std::cout << "MATCH: point lies inside IBEX's certified solution box n." << matched_box
                  << " -> SOUND." << std::endl;
        return 0;
    } else if (residual_ok) {
        std::cout << "NO MATCH against the 16 certified boxes (falls just outside one, "
                     "but all residuals are within Gurobi's feasibility tolerance " << feas_tol
                  << ") -> effectively SOUND; the box test alone was too strict here." << std::endl;
        return 0;
    } else {
        std::cout << "NO MATCH against the 16 certified boxes AND at least one residual "
                     "interval lies entirely outside Gurobi's feasibility tolerance ("
                  << feas_tol << ") -> Gurobi's reported solution is CERTIFIED UNSOUND." << std::endl;
        return 1;
    }
}
