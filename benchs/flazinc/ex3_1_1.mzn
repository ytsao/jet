% 變數宣告與範圍定義 (對應 Variables)
var 100.0..10000.0: x1;
var 1000.0..10000.0: x2;
var 1000.0..10000.0: x3;
var 10.0..1000.0: x4;
var 10.0..1000.0: x5;
var 10.0..1000.0: x6;
var 10.0..1000.0: x7;
var 10.0..1000.0: x8;

% 約束條件 (對應 Constraints)
% 線性約束部分
constraint 0.0025 * x4 + 0.0025 * x6 <= 1.0;
constraint -0.0025 * x4 + 0.0025 * x5 + 0.0025 * x7 <= 1.0;
constraint -0.01 * x5 + 0.01 * x8 <= 1.0;

% 非線性約束部分
constraint 100.0 * x1 - x1 * x6 + 833.33252 * x4 <= 83333.333;
constraint x2 * x4 - x2 * x7 - 1250.0 * x4 + 1250.0 * x5 <= 0.0;
constraint x3 * x5 - x3 * x8 - 2500.0 * x5 <= -1250000.0;

% 目標函數 (對應 minimize x1 + x2 + x3)
% solve minimize x1 + x2 + x3;
solve satisfy;

% 輸出結果格式
output [
  "x1 = \(x1);\n",
  "x2 = \(x2);\n",
  "x3 = \(x3);\n",
  "x4 = \(x4);\n",
  "x5 = \(x5);\n",
  "x6 = \(x6);\n",
  "x7 = \(x7);\n",
  "x8 = \(x8);\n",
  "Objective Value (x1+x2+x3) = \(x1 + x2 + x3)\n"
];
