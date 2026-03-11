% 變數宣告：定義一個包含 5 個元素的陣列，範圍皆為 [-1e8, 1e8]
array[1..5] of var -10.0..10.0: x;

% 約束條件 (對應 BCH 的 x(1) 到 x(5))
% 注意：MiniZinc 陣列索引從 1 開始，與您的 BCH 語法一致

constraint -6.0 + 2.0*x[1] + x[2] + x[3] + x[4] + x[5] = 0.0;
constraint -6.0 + x[1] + 2.0*x[2] + x[3] + x[4] + x[5] = 0.0;
constraint -6.0 + x[1] + x[2] + 2.0*x[3] + x[4] + x[5] = 0.0;
constraint -6.0 + x[1] + x[2] + x[3] + 2.0*x[4] + x[5] = 0.0;

% 最後一個非線性約束：x1 * x2 * x3 * x4 * x5 = 1
constraint -1.0 + x[1] * x[2] * x[3] * x[4] * x[5] = 0.0;

% 求解目標：尋找滿足條件的解
solve satisfy;
% constraint x[1] = -0.001332;


% 輸出結果
output [
    "x = \(x);\n"
];
