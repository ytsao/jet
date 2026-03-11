% 定義常數
float: h = 1.0 / 961.0;

% 變數宣告：x[1..30]，範圍從 -1e8 到 20.0
array[1..30] of var -100000000.0..20.0: x;

% 第一條約束 (邊界情況)
constraint h * exp(x[1]) - 2.0 * x[1] + x[2] = 0.0;

% 中間的重複約束 (第 2 條到第 29 條)
% h*exp(x(i)) + x(i-1) - 2*x(i) + x(i+1) = 0
constraint forall(i in 2..29) (
    h * exp(x[i]) + x[i-1] - 2.0 * x[i] + x[i+1] = 0.0
);

% 最後一條約束 (邊界情況)
constraint h * exp(x[30]) + x[29] - 2.0 * x[30] = 0.0;

% 求解目標
solve satisfy;

% 輸出結果
output [ "x[\(i)] = \(x[i]);\n" | i in 1..30 ];
