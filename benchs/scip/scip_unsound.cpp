#include <iostream>
#include <vector>
#include <string>

/* 引入 SCIP 標頭檔 */
#include "objscip/objscip.h"
#include "scip/scipdefplugins.h"

void Brown05() {
    SCIP* scip = nullptr;

    // 1. 初始化 SCIP 環境
    SCIPcreate(&scip);
    SCIPincludeDefaultPlugins(scip);
    SCIPcreateProbBasic(scip, "BCH_Conversion");
    SCIPsetObjsense(scip, SCIP_OBJSENSE_MINIMIZE);

    try {
        // 2. 定義變數 x[0...4]
        std::vector<SCIP_VAR*> x(5);
        for (int i = 0; i < 5; ++i) {
            std::string name = "x" + std::to_string(i);
            SCIPcreateVarBasic(scip, &x[i], name.c_str(), -10.0, 10.0, 0.0, SCIP_VARTYPE_CONTINUOUS);
            SCIPaddVar(scip, x[i]);
        }

        // 3. 線性約束條件
        // -6.0 + 2*x0 + x1 + x2 + x3 + x4 == 0  =>  2*x0 + x1 + x2 + x3 + x4 = 6
        for (int i = 0; i < 4; ++i) {
            SCIP_CONS* cons;
            std::string cname = "lin_cons" + std::to_string(i);
            SCIPcreateConsBasicLinear(scip, &cons, cname.c_str(), 0, nullptr, nullptr, 6.0, 6.0);
            
            for (int j = 0; j < 5; ++j) {
                SCIPaddCoefLinear(scip, cons, x[j], (i == j ? 2.0 : 1.0));
            }
            SCIPaddCons(scip, cons);
            SCIPreleaseCons(scip, &cons);
        }

        // 4. 非線性約束：SCIP 不需要像 Gurobi 那樣手動拆解乘積，
        // 它支援複雜的非線性表達式，但這裡我們遵循原邏輯使用輔助變數 t
        std::vector<SCIP_VAR*> t(4);
        for (int i = 0; i < 4; ++i) {
            std::string tname = "t" + std::to_string(i+1);
            SCIPcreateVarBasic(scip, &t[i], tname.c_str(), -1e5, 1e5, 0.0, SCIP_VARTYPE_CONTINUOUS);
            SCIPaddVar(scip, t[i]);
        }

        // 定義乘積約束，例如 t1 = x0 * x1  =>  t1 - x0 * x1 = 0
        auto add_prod_cons = [&](const char* name, SCIP_VAR* res, SCIP_VAR* v1, SCIP_VAR* v2) -> SCIP_RETCODE {
            SCIP_CONS* cons = nullptr;
            std::string expr_str = std::string(SCIPvarGetName(res)) + " - " + 
                                   SCIPvarGetName(v1) + " * " + SCIPvarGetName(v2) + " == 0";
            
            SCIP_Bool success = FALSE;
            // 使用 SCIP_CALL 確保捕捉底層錯誤
            SCIP_CALL( SCIPparseCons(scip, &cons, expr_str.c_str(), 
                                     TRUE, TRUE, TRUE, TRUE, TRUE, FALSE, FALSE, FALSE, FALSE, FALSE, &success) );
            
            if (!success) {
                std::cerr << "解析約束失敗: " << expr_str << std::endl;
                return SCIP_ERROR; // 發生解析錯誤時回傳錯誤碼
            }
            
            SCIP_CALL( SCIPaddCons(scip, cons) );
            SCIP_CALL( SCIPreleaseCons(scip, &cons) );

            return SCIP_OKAY; // 成功執行
        };

        add_prod_cons("prod1", t[0], x[0], x[1]);
        add_prod_cons("prod2", t[1], t[0], x[2]);
        add_prod_cons("prod3", t[2], t[1], x[3]);
        add_prod_cons("prod4", t[3], t[2], x[4]);

        // t4 == 1.0 (線性約束)
        SCIP_CONS* final_cons;
        SCIPcreateConsBasicLinear(scip, &final_cons, "final_t4", 1, &t[3], nullptr, 1.0, 1.0);
        SCIP_Real one = 1.0;
        SCIPaddCoefLinear(scip, final_cons, t[3], 1.0);
        SCIPaddCons(scip, final_cons);
        SCIPreleaseCons(scip, &final_cons);

        // 5. 設定參數
        SCIPsetRealParam(scip, "limits/time", 300.0);

        // 6. 求解
        SCIPsolve(scip);

        // 7. 輸出結果
        SCIP_STATUS status = SCIPgetStatus(scip);
        if (status == SCIP_STATUS_OPTIMAL || SCIPgetNSols(scip) > 0) {
            SCIP_SOL* sol = SCIPgetBestSol(scip);
            std::cout << "找到解: x = [";
            for (int i = 0; i < 5; i++) {
                std::cout << SCIPgetSolVal(scip, sol, x[i]) << (i == 4 ? "" : ", ");
            }
            std::cout << "]" << std::endl;
        } else {
            std::cout << "未找到可行解，狀態碼: " << status << std::endl;
        }

        // 釋放變數
        for (auto v : x) SCIPreleaseVar(scip, &v);
        for (auto v : t) SCIPreleaseVar(scip, &v);

    } catch (...) {
        std::cerr << "發生錯誤" << std::endl;
    }

    // 釋放 SCIP
    SCIPfree(&scip);
}




int main() {
    std::cout << " ===== Brown-05 ===== \n";
    Brown05();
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
    // std::cout << " ===== Kin1 ========= \n";
    // Kin1();

    return 0;
}
