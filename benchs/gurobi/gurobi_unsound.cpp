#include "gurobi_c++.h"
#include <iostream>
#include <vector>
#include <iomanip>

void Brown05() {
    try {
        // 1. 初始化環境與模型
        GRBEnv env = GRBEnv(true);
        env.start();
        GRBModel model = GRBModel(env);
        model.set(GRB_StringAttr_ModelName, "BCH_Conversion");

        // 2. 定義變數 x[0...4] (範圍 -10.0 到 10.0)
        GRBVar x[5];
        for (int i = 0; i < 5; i++) {
            x[i] = model.addVar(-10.0, 10.0, 0.0, GRB_CONTINUOUS, "x" + std::to_string(i));
        }

        // 3. 線性約束條件
        model.addConstr(-6.0 + 2.0*x[0] + x[1] + x[2] + x[3] + x[4] == 0.0);
        model.addConstr(-6.0 + x[0] + 2.0*x[1] + x[2] + x[3] + x[4] == 0.0);
        model.addConstr(-6.0 + x[0] + x[1] + 2.0*x[2] + x[3] + x[4] == 0.0);
        model.addConstr(-6.0 + x[0] + x[1] + x[2] + 2.0*x[3] + x[4] == 0.0);

        // 4. 非線性約束：拆解乘積 x0*x1*x2*x3*x4 = 1
        double prod_lb = -1e5, prod_ub = 1e5;
        GRBVar t1 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t1");
        GRBVar t2 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t2");
        GRBVar t3 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t3");
        GRBVar t4 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t4");

        // 使用 addQConstr 處理變數相乘
        model.addQConstr(t1 == x[0] * x[1]);
        model.addQConstr(t2 == t1 * x[2]);
        model.addQConstr(t3 == t2 * x[3]);
        model.addQConstr(t4 == t3 * x[4]);
        model.addConstr(t4 == 1.0);

        // 5. 設定求解目標 (滿足問題，設為常數 0)
        model.setObjective(GRBQuadExpr(0), GRB_MINIMIZE);

        // 6. 參數設定與執行
        model.set(GRB_DoubleParam_TimeLimit, 300.0);
        model.optimize();

        // 7. 輸出結果
        int status = model.get(GRB_IntAttr_Status);
        if (status == GRB_OPTIMAL) {
            std::cout << "找到解: x = [";
            for (int i = 0; i < 5; i++) {
                std::cout << x[i].get(GRB_DoubleAttr_X) << (i == 4 ? "" : ", ");
            }
            std::cout << "]" << std::endl;
        } else {
            std::cout << "未找到可行解，狀態碼: " << status << std::endl;
        }

    } catch (GRBException e) {
        std::cout << "錯誤碼: " << e.getErrorCode() << " - " << e.getMessage() << std::endl;
    }
}

void Brown06() {
     try {
        // 1. 初始化環境與模型
        GRBEnv env = GRBEnv(true);
        env.start();
        GRBModel model = GRBModel(env);
        model.set(GRB_StringAttr_ModelName, "BCH_Conversion_6Vars");

        // 2. 定義變數 x[0...5] (範圍 -10.0 到 10.0)
        GRBVar x[6];
        for (int i = 0; i < 6; i++) {
            x[i] = model.addVar(-10.0, 10.0, 0.0, GRB_CONTINUOUS, "x" + std::to_string(i));
        }

        // 3. 線性約束條件
        model.addConstr(-7.0 + 2.0*x[0] + x[1] + x[2] + x[3] + x[4] + x[5] == 0.0);
        model.addConstr(-7.0 + x[0] + 2.0*x[1] + x[2] + x[3] + x[4] + x[5] == 0.0);
        model.addConstr(-7.0 + x[0] + x[1] + 2.0*x[2] + x[3] + x[4] + x[5] == 0.0);
        model.addConstr(-7.0 + x[0] + x[1] + x[2] + 2.0*x[3] + x[4] + x[5] == 0.0);
        model.addConstr(-7.0 + x[0] + x[1] + x[2] + x[3] + 2.0*x[4] + x[5] == 0.0);

        // 4. 非線性約束：連乘拆解 x0*x1*x2*x3*x4*x5 = 1
        double prod_lb = -1e6, prod_ub = 1e6; // 六變數範圍略微放大
        GRBVar t1 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t1");
        GRBVar t2 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t2");
        GRBVar t3 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t3");
        GRBVar t4 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t4");
        GRBVar t5 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t5");

        // 使用 addQConstr 加入二次約束
        model.addQConstr(t1 == x[0] * x[1]);
        model.addQConstr(t2 == t1 * x[2]);
        model.addQConstr(t3 == t2 * x[3]);
        model.addQConstr(t4 == t3 * x[4]);
        model.addQConstr(t5 == t4 * x[5]);
        model.addConstr(t5 == 1.0);

        // 5. 設定目標函數 (設為常數 0)
        model.setObjective(GRBQuadExpr(0), GRB_MINIMIZE);

        // 6. 設定參數並執行
        model.set(GRB_DoubleParam_TimeLimit, 300.0);
        model.optimize();

        // 7. 輸出結果
        int status = model.get(GRB_IntAttr_Status);
        if (status == GRB_OPTIMAL) {
            std::cout << "找到解: x = [";
            for (int i = 0; i < 6; i++) {
                std::cout << x[i].get(GRB_DoubleAttr_X) << (i == 5 ? "" : ", ");
            }
            std::cout << "]" << std::endl;
        } else {
            std::cout << "未找到可行解，狀態碼: " << status << std::endl;
        }

    } catch (GRBException e) {
        std::cout << "錯誤碼: " << e.getErrorCode() << " - " << e.getMessage() << std::endl;
    }
}

void Brown07() {
    try {
        // 1. 初始化環境與模型
        GRBEnv env = GRBEnv(true);
        env.start();
        GRBModel model = GRBModel(env);
        model.set(GRB_StringAttr_ModelName, "BCH_Conversion_7Vars");

        // 2. 定義變數 x[0...6] (範圍 -10.0 到 10.0)
        GRBVar x[7];
        for (int i = 0; i < 7; i++) {
            x[i] = model.addVar(-10.0, 10.0, 0.0, GRB_CONTINUOUS, "x" + std::to_string(i));
        }

        // 3. 線性約束條件
        model.addConstr(-8.0 + 2.0*x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] == 0.0);
        model.addConstr(-8.0 + x[0] + 2.0*x[1] + x[2] + x[3] + x[4] + x[5] + x[6] == 0.0);
        model.addConstr(-8.0 + x[0] + x[1] + 2.0*x[2] + x[3] + x[4] + x[5] + x[6] == 0.0);
        model.addConstr(-8.0 + x[0] + x[1] + x[2] + 2.0*x[3] + x[4] + x[5] + x[6] == 0.0);
        model.addConstr(-8.0 + x[0] + x[1] + x[2] + x[3] + 2.0*x[4] + x[5] + x[6] == 0.0);
        model.addConstr(-8.0 + x[0] + x[1] + x[2] + x[3] + x[4] + 2.0*x[5] + x[6] == 0.0);

        // 4. 非線性約束：連乘拆解 x0*x1*x2*x3*x4*x5*x6 = 1
        double prod_lb = -1e7, prod_ub = 1e7;
        GRBVar t1 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t1");
        GRBVar t2 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t2");
        GRBVar t3 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t3");
        GRBVar t4 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t4");
        GRBVar t5 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t5");
        GRBVar t6 = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t6");

        // 使用 addQConstr 加入二次約束
        model.addQConstr(t1 == x[0] * x[1]);
        model.addQConstr(t2 == t1 * x[2]);
        model.addQConstr(t3 == t2 * x[3]);
        model.addQConstr(t4 == t3 * x[4]);
        model.addQConstr(t5 == t4 * x[5]);
        model.addQConstr(t6 == t5 * x[6]);
        model.addConstr(t6 == 1.0);

        // 5. 設定求解目標 (滿足問題，設為常數 0)
        model.setObjective(GRBQuadExpr(0), GRB_MINIMIZE);

        // 針對非線性乘積問題，建議開啟 NonConvex 參數
        model.set(GRB_IntParam_NonConvex, 2);

        // 6. 設定參數並執行
        model.set(GRB_DoubleParam_TimeLimit, 300.0);
        model.optimize();

        // 7. 輸出結果
        int status = model.get(GRB_IntAttr_Status);
        if (status == GRB_OPTIMAL) {
            std::cout << "找到解: x = [";
            for (int i = 0; i < 7; i++) {
                std::cout << x[i].get(GRB_DoubleAttr_X) << (i == 6 ? "" : ", ");
            }
            std::cout << "]" << std::endl;
        } else {
            std::cerr << "未找到可行解，狀態碼: " << status << std::endl;
        }

    } catch (GRBException e) {
        std::cerr << "Gurobi 錯誤碼: " << e.getErrorCode() << " - " << e.getMessage() << std::endl;
    } catch (...) {
        std::cerr << "發生未知錯誤" << std::endl;
    }
}

void Brown10() {
    try {
        // 1. 環境與模型建立
        GRBEnv env = GRBEnv(true);
        env.start();
        GRBModel model = GRBModel(env);
        model.set(GRB_StringAttr_ModelName, "BCH_Conversion_10Vars");

        // 2. 定義變數 x[0..9]
        GRBVar x[10];
        for (int i = 0; i < 10; i++) {
            x[i] = model.addVar(-10.0, 10.0, 0.0, GRB_CONTINUOUS, "x" + std::to_string(i));
        }

        // 3. 線性約束條件 (共 9 條)
        for (int i = 0; i < 9; i++) {
            GRBLinExpr expr = -11.0;
            for (int j = 0; j < 10; j++) {
                if (i == j) {
                    expr += 2.0 * x[j];
                } else {
                    expr += 1.0 * x[j];
                }
            }
            model.addConstr(expr == 0.0);
        }

        // 4. 非線性約束：連乘拆解 x0*x1*...*x9 = 1
        double prod_lb = -1e10, prod_ub = 1e10;
        GRBVar t[9]; // 需要 9 個輔助變數 t0..t8 (對應 Python 的 t1..t9)
        for (int i = 0; i < 9; i++) {
            t[i] = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t" + std::to_string(i+1));
        }

        model.addQConstr(t[0] == x[0] * x[1]); // t1 = x0 * x1
        for (int i = 1; i < 9; i++) {
            model.addQConstr(t[i] == t[i-1] * x[i+1]); // t[i] = t[i-1] * x[i+1]
        }
        model.addConstr(t[8] == 1.0); // t9 = 1.0

        // 5. 設定求解目標與參數
        model.setObjective(GRBQuadExpr(0), GRB_MINIMIZE);
        model.set(GRB_IntParam_NonConvex, 2); // 處理非凸二次約束
        model.set(GRB_DoubleParam_TimeLimit, 300.0);

        // 6. 執行求解
        model.optimize();

        // 7. 輸出結果
        int status = model.get(GRB_IntAttr_Status);
        if (status == GRB_OPTIMAL) {
            std::cout << "找到解: x = [";
            for (int i = 0; i < 10; i++) {
                std::cout << x[i].get(GRB_DoubleAttr_X) << (i == 9 ? "" : ", ");
            }
            std::cout << "]" << std::endl;
        } else {
            std::cout << "未找到可行解，狀態碼: " << status << std::endl;
        }

    } catch (GRBException e) {
        std::cerr << "Gurobi 錯誤碼: " << e.getErrorCode() << " - " << e.getMessage() << std::endl;
    } catch (std::exception& e) {
        std::cerr << "標準異常: " << e.what() << std::endl;
    } catch (...) {
        std::cerr << "發生未知錯誤" << std::endl;
    }

}

void Brown11() {
    try {
        // 1. 建立模型
        GRBEnv env = GRBEnv(true);
        env.start();
        GRBModel model = GRBModel(env);
        model.set(GRB_StringAttr_ModelName, "BCH_Conversion_11Vars");

        // 2. 定義變數 x[0..10] (範圍 -10.0 到 10.0)
        GRBVar x[11];
        for (int i = 0; i < 11; i++) {
            x[i] = model.addVar(-10.0, 10.0, 0.0, GRB_CONTINUOUS, "x" + std::to_string(i));
        }

        // 3. 線性約束條件 (10 條)
        for (int i = 0; i < 10; i++) {
            GRBLinExpr expr = -12.0;
            for (int j = 0; j < 11; j++) {
                if (i == j) {
                    expr += 2.0 * x[j];
                } else {
                    expr += 1.0 * x[j];
                }
            }
            model.addConstr(expr == 0.0);
        }

        // 4. 非線性約束：x0 * x1 * ... * x10 = 1
        double prod_lb = -1e11, prod_ub = 1e11;
        GRBVar t[10]; // t1..t10
        for (int i = 0; i < 10; i++) {
            t[i] = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t" + std::to_string(i + 1));
        }

        // 拆解連乘積
        model.addQConstr(t[0] == x[0] * x[1]); // t1 = x0 * x1
        for (int i = 1; i < 10; i++) {
            model.addQConstr(t[i] == t[i - 1] * x[i + 1]); // t2 = t1*x2, t3 = t2*x3...
        }
        model.addConstr(t[9] == 1.0); // t10 = 1.0

        // 5. 設定求解目標 (設為 0)
        model.setObjective(GRBQuadExpr(0), GRB_MINIMIZE);

        // 6. 設定參數並執行
        model.set(GRB_IntParam_NonConvex, 2); // 處理連乘非凸問題
        model.set(GRB_DoubleParam_TimeLimit, 300.0);
        model.optimize();

        // 7. 輸出結果
        int status = model.get(GRB_IntAttr_Status);
        if (status == GRB_OPTIMAL) {
            std::cout << "找到解: x = [";
            for (int i = 0; i < 11; i++) {
                std::cout << x[i].get(GRB_DoubleAttr_X) << (i == 10 ? "" : ", ");
            }
            std::cout << "]" << std::endl;
        } else {
            std::cout << "未找到可行解，狀態碼: " << status << std::endl;
        }

    } catch (GRBException& e) {
        std::cerr << "Gurobi 錯誤碼: " << e.getErrorCode() << " - " << e.getMessage() << std::endl;
    } catch (const std::exception& e) {
        std::cerr << "標準異常: " << e.what() << std::endl;
    } catch (...) {
        std::cerr << "發生未知錯誤" << std::endl;
    }
}

void Brown20() {
    try {
        // 1. 初始化環境與模型
        GRBEnv env = GRBEnv(true);
        env.start();
        GRBModel model = GRBModel(env);
        model.set(GRB_StringAttr_ModelName, "BCH_Conversion_20Vars");

        // 2. 定義變數 x[0..19] (範圍 -10.0 到 10.0)
        GRBVar x[20];
        for (int i = 0; i < 20; i++) {
            x[i] = model.addVar(-10.0, 10.0, 0.0, GRB_CONTINUOUS, "x" + std::to_string(i));
        }

        // 3. 線性約束條件 (共 19 條，對應 Python 代碼)
        // 規則：-21.0 + sum(x_j) + x_i = 0  (即除了 x_i 是 2倍，其餘是 1倍)
        for (int i = 0; i < 19; i++) {
            GRBLinExpr expr = -21.0;
            for (int j = 0; j < 20; j++) {
                if (i == j) {
                    expr += 2.0 * x[j];
                } else {
                    expr += 1.0 * x[j];
                }
            }
            model.addConstr(expr == 0.0, "c" + std::to_string(i));
        }

        // 4. 非線性約束：連乘拆解 x0 * x1 * ... * x19 = 1
        double prod_lb = -1e15, prod_ub = 1e15; // 20個變數連乘範圍較大
        GRBVar t[19]; // t1..t19 (索引 0..18)
        for (int i = 0; i < 19; i++) {
            t[i] = model.addVar(prod_lb, prod_ub, 0.0, GRB_CONTINUOUS, "t" + std::to_string(i + 1));
        }

        // 建立二次約束鏈
        model.addQConstr(t[0] == x[0] * x[1], "q1"); // t1 = x0 * x1
        for (int i = 1; i < 19; i++) {
            model.addQConstr(t[i] == t[i - 1] * x[i + 1], "q" + std::to_string(i + 1));
        }
        model.addConstr(t[18] == 1.0, "final_prod"); // t19 = 1.0

        // 5. 設定目標函數與參數
        model.setObjective(GRBQuadExpr(0), GRB_MINIMIZE);
        model.set(GRB_IntParam_NonConvex, 2);      // 必備：處理非凸二次約束
        model.set(GRB_DoubleParam_TimeLimit, 300.0);

        // 6. 執行求解
        model.optimize();

        // 7. 輸出結果
        int status = model.get(GRB_IntAttr_Status);
        if (status == GRB_OPTIMAL) {
            std::cout << "找到解: x = [";
            for (int i = 0; i < 20; i++) {
                std::cout << x[i].get(GRB_DoubleAttr_X) << (i == 19 ? "" : ", ");
            }
            std::cout << "]" << std::endl;
        } else {
            std::cout << "未找到可行解，狀態碼: " << status << std::endl;
        }

    } catch (GRBException& e) {
        std::cerr << "Gurobi 錯誤碼: " << e.getErrorCode() << " - " << e.getMessage() << std::endl;
    } catch (const std::exception& e) {
        std::cerr << "標準異常: " << e.what() << std::endl;
    } catch (...) {
        std::cerr << "發生未知錯誤" << std::endl;
    }
}

void Kin1() {
    try {
        GRBEnv env = GRBEnv(true);
        env.start();
        GRBModel model = GRBModel(env);
        model.set(GRB_StringAttr_ModelName, "IBEX_Trig_System");

        double pi = 3.141592653589793;

        // 1. 定義角度變數 t1...t6
        std::vector<GRBVar> t(7);
        std::vector<GRBVar> ct(7);
        std::vector<GRBVar> st(7);

        for (int i = 1; i <= 6; i++) {
            t[i] = model.addVar(0.0, 2.0 * pi, 0.0, GRB_CONTINUOUS, "t" + std::to_string(i));
            ct[i] = model.addVar(-1.0, 1.0, 0.0, GRB_CONTINUOUS, "ct" + std::to_string(i));
            st[i] = model.addVar(-1.0, 1.0, 0.0, GRB_CONTINUOUS, "st" + std::to_string(i));

            // 使用 Gurobi 內建三角函數約束
            model.addGenConstrCos(t[i], ct[i], "cos_t" + std::to_string(i));
            model.addGenConstrSin(t[i], st[i], "sin_t" + std::to_string(i));
        }

        // 輔助函式：處理兩個變數相乘
        auto mul = [&](GRBVar a, GRBVar b) {
            GRBVar res = model.addVar(-1.0, 1.0, 0.0, GRB_CONTINUOUS, "");
            model.addQConstr(res == a * b);
            return res;
        };

        // --- Constraints ---

        // Eq1: -0.4077 + ct2*ct6 + ct3*ct6 + ct4*ct6 + ct5*st2*st6 - ct5*st3*st6 - ct5*st4*st6 = 0
        GRBVar st2st6 = mul(st[2], st[6]);
        GRBVar st3st6 = mul(st[3], st[6]);
        GRBVar st4st6 = mul(st[4], st[6]);
        model.addConstr(-0.4077 + mul(ct[2], ct[6]) + mul(ct[3], ct[6]) + mul(ct[4], ct[6]) 
                        + mul(ct[5], st2st6) - mul(ct[5], st3st6) - mul(ct[5], st4st6) == 0);

        // Eq2: -1.9115 + ct5*st1 + ct1*ct2*st5 + ct1*ct3*st5 + ct1*ct4*st5 = 0
        GRBVar ct1st5 = mul(ct[1], st[5]);
        model.addConstr(-1.9115 + mul(ct[5], st[1]) + mul(ct1st5, ct[2]) + mul(ct1st5, ct[3]) + mul(ct1st5, ct[4]) == 0);

        // Eq3: -1.9791 + st2*st5 + st3*st5 + st4*st5 = 0
        model.addConstr(-1.9791 + mul(st[2], st[5]) + mul(st[3], st[5]) + mul(st[4], st[5]) == 0);

        // Eq4: -4.0616 + 3*ct1*ct2 + 2*ct1*ct3 + ct1*ct4 = 0
        model.addConstr(-4.0616 + 3*mul(ct[1], ct[2]) + 2*mul(ct[1], ct[3]) + mul(ct[1], ct[4]) == 0);

        // Eq5: -1.7172 + 3*ct2*st1 + 2*ct3*st1 + ct4*st1 = 0
        model.addConstr(-1.7172 + 3*mul(ct[2], st[1]) + 2*mul(ct[3], st[1]) + mul(ct[4], st[1]) == 0);

        // Eq6: -3.9701 + 3*st2 + 2*st3 + st4 = 0
        model.addConstr(-3.9701 + 3*st[2] + 2*st[3] + st[4] == 0);

        // 2. 求解參數設定
        model.set(GRB_IntParam_NonConvex, 2); // 處理非凸與二次項
        model.set(GRB_DoubleParam_FuncPieceError, 1e-5); // 設定三角函數逼近精度
        model.optimize();

        // 3. 輸出
        if (model.get(GRB_IntAttr_Status) == GRB_OPTIMAL) {
            std::cout << std::fixed << std::setprecision(15); 
            std::cout << "Solution Found:" << std::endl;
            for (int i = 1; i <= 6; i++) {
                std::cout << "t" << i << " = " << t[i].get(GRB_DoubleAttr_X) << std::endl;
            }
        }

    } catch (GRBException& e) {
        std::cerr << "Error code: " << e.getErrorCode() << " - " << e.getMessage() << std::endl;
    }
}

int main() {
    // std::cout << " ===== Brown-05 ===== \n";
    // Brown05();
    // std::cout << " ===== Brown-06 ===== \n";
    // Brown06();
    // std::cout << " ===== Brown-07 ===== \n";
    // Brown07();
    // std::cout << " ===== Brown-10 ===== \n";
    // Brown10();
    // std::cout << " ===== Brown-11 ===== \n";
    // Brown11();
    // std::cout << " ===== Brown-20 ===== \n";
    // Brown20();
    std::cout << " ===== Kin1 ========= \n";
    Kin1();

    return 0;
}
