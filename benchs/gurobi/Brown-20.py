import gurobipy as gp
from gurobipy import GRB

# 1. 建立模型
model = gp.Model("BCH_Conversion")

# 2. 定義變數 (對應 x[1..20], 範圍 -10.0 到 10.0)
# Gurobi 預設下限為 0，所以必須明確指定 lb
x = model.addVars(20, lb=-10.0, ub=10.0, vtype=GRB.CONTINUOUS, name="x")

# 3. 線性約束條件 (索引從 0 開始)
model.addConstr(-21.0 + 2.0*x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + 2.0*x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + 2.0*x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + 2.0*x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + 2.0*x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + 2.0*x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + 2.0*x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + 2.0*x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + 2.0*x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + 2.0*x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + 2.0*x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + 2.0*x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + 2.0*x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + 2.0*x[13] + x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + 2.0*x[14] + x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + 2.0*x[15] + x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + 2.0*x[16] + x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + 2.0*x[17] + x[18] + x[19] == 0.0)
model.addConstr(-21.0 + x[0] + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7] + x[8] + x[9] + x[10] + x[11] + x[12] + x[13] + x[14] + x[15] + x[16] + x[17] + 2.0*x[18] + x[19] == 0.0)


# 4. 非線性約束：x1 * x2 * x3 * x4 * x5 * x6 * x7 * x8 * x9 * x10 * x11 = 1
# Gurobi 只接受二次（雙變數乘積）約束，用輔助變數拆成 t1=x[0]*x[1], t2=t1*x[2], ...
# 每步用 addConstr(aux == var1 * var2) 加入二次約束
prod_lb, prod_ub = -1e5, 1e5  # 十一變數乘積範圍約 [-10^5, 10^5]
t1 = model.addVar(lb=prod_lb, ub=prod_ub, name="t1")
t2 = model.addVar(lb=prod_lb, ub=prod_ub, name="t2")
t3 = model.addVar(lb=prod_lb, ub=prod_ub, name="t3")
t4 = model.addVar(lb=prod_lb, ub=prod_ub, name="t4")
t5 = model.addVar(lb=prod_lb, ub=prod_ub, name="t5")
t6 = model.addVar(lb=prod_lb, ub=prod_ub, name="t6")
t7 = model.addVar(lb=prod_lb, ub=prod_ub, name="t7")
t8 = model.addVar(lb=prod_lb, ub=prod_ub, name="t8")
t9 = model.addVar(lb=prod_lb, ub=prod_ub, name="t9")
t10 = model.addVar(lb=prod_lb, ub=prod_ub, name="t10")
t11 = model.addVar(lb=prod_lb, ub=prod_ub, name="t11")
t12 = model.addVar(lb=prod_lb, ub=prod_ub, name="t12")
t13 = model.addVar(lb=prod_lb, ub=prod_ub, name="t13")
t14 = model.addVar(lb=prod_lb, ub=prod_ub, name="t14")
t15 = model.addVar(lb=prod_lb, ub=prod_ub, name="t15")
t16 = model.addVar(lb=prod_lb, ub=prod_ub, name="t16")
t17 = model.addVar(lb=prod_lb, ub=prod_ub, name="t17")
t18 = model.addVar(lb=prod_lb, ub=prod_ub, name="t18")
t19 = model.addVar(lb=prod_lb, ub=prod_ub, name="t19")
model.addConstr(t1 == x[0] * x[1])
model.addConstr(t2 == t1 * x[2])
model.addConstr(t3 == t2 * x[3])
model.addConstr(t4 == t3 * x[4])
model.addConstr(t5 == t4 * x[5])
model.addConstr(t6 == t5 * x[6])
model.addConstr(t7 == t6 * x[7])
model.addConstr(t8 == t7 * x[8])
model.addConstr(t9 == t8 * x[9])
model.addConstr(t10 == t9 * x[10])
model.addConstr(t11 == t10 * x[11])
model.addConstr(t12 == t11 * x[12])
model.addConstr(t13 == t12 * x[13])
model.addConstr(t14 == t13 * x[14])
model.addConstr(t15 == t14 * x[15])
model.addConstr(t16 == t15 * x[16])
model.addConstr(t17 == t16 * x[17])
model.addConstr(t18 == t17 * x[18])
model.addConstr(t19 == t18 * x[19])
model.addConstr(t19 == 1.0)

# 5. 設定求解目標 (solve satisfy 在 Gurobi 中通常不設目標或設為常數)
model.setObjective(0, GRB.MINIMIZE)

# 6. 執行求解
model.setParam("TimeLimit", 300)
model.optimize()

# 7. 輸出結果
if model.status == GRB.OPTIMAL:
    res = [x[i].X for i in range(20)]
    print(f"找到解: x = {res}")
else:
    print("未找到可行解")