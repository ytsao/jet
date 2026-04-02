% 變數定義：20 個變數，範圍為 [-10, 10]
array[1..20] of var -100000000.0..100000000.0: x;

% 約束條件
% 前 19 個線性方程符合模式：-21 + sum(x) + x[i] = 0
constraint forall(i in 1..19) (
    -21.0 + sum(j in 1..20)(x[j]) + x[i] = 0.0
);

% 第 20 個方程：所有 20 個變數的乘積等於 1
constraint -1.0 + product(i in 1..20)(x[i]) = 0.0;

% 求解目標
solve satisfy;

% 輸出結果
output ["x = \(x);\n"];
