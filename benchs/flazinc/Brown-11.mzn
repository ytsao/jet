% 變數定義：11 個變數，範圍為 [-10, 10]
array[1..11] of var -100000000.0..100000000.0: x;

% 約束條件
% 前 10 個線性方程符合模式：-12 + sum(x) + x[i] = 0
constraint forall(i in 1..10) (
    -12.0 + sum(j in 1..11)(x[j]) + x[i] = 0.0
);

% 第 11 個方程：所有變數的乘積等於 1
constraint -1.0 + product(i in 1..11)(x[i]) = 0.0;

% 求解目標：滿足所有條件
solve satisfy;

% 輸出結果
output ["x = \(x);\n"];
