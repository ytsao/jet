% Use this editor as a MiniZinc scratch book
% 變數宣告：定義一個包含 6 個元素的陣列，範圍為 [-1e8, 1e8]
array[1..6] of var -10.0..10.0: x;

% 約束條件 (對應原始系統)

% 前 5 條線性方程
constraint -7.0 + 2.0*x[1] + x[2] + x[3] + x[4] + x[5] + x[6] = 0.0;
constraint -7.0 + x[1] + 2.0*x[2] + x[3] + x[4] + x[5] + x[6] = 0.0;
constraint -7.0 + x[1] + x[2] + 2.0*x[3] + x[4] + x[5] + x[6] = 0.0;
constraint -7.0 + x[1] + x[2] + x[3] + 2.0*x[4] + x[5] + x[6] = 0.0;
constraint -7.0 + x[1] + x[2] + x[3] + x[4] + 2.0*x[5] + x[6] = 0.0;

% 第 6 條非線性方程：x1 * x2 * x3 * x4 * x5 * x6 = 1
constraint -1.0 + x[1] * x[2] * x[3] * x[4] * x[5] * x[6] = 0.0;

% 求解目標：尋找滿足條件的解
solve satisfy;

% 輸出結果
output [
    "x = \(x);\n"
];
