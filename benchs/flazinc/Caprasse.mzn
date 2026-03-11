% 變數宣告 (對應 Variables)
var -10.0..10.0: x;
var -10.0..10.0: y;
var -10.0..10.0: z;
var -10.0..10.0: t;

% 約束條件 (對應 Constraints)
% 第 1 條
constraint -2.0*x + 2.0*t*x*y - z + y*y*z = 0.0;

% 第 2 條
constraint 2.0 + 4.0*x*x - 10.0*t*y + 4.0*t*x*x*y - 10.0*y*y + 2.0*t*y*y*y + 4.0*x*z - x*x*x*z + 4.0*x*y*y*z = 0.0;

% 第 3 條
constraint -x + t*t*x - 2.0*z + 2.0*t*y*z = 0.0;

% 第 4 條
constraint 2.0 - 10.0*t*t - 10.0*t*y + 2.0*t*t*t*y + 4.0*x*z + 4.0*t*t*x*z + 4.0*z*z + 4.0*t*y*z*z - x*z*z*z = 0.0;

% 求解目標：尋找滿足所有條件的解
solve satisfy;

% 輸出結果
output [
  "x = \(x);\n",
  "y = \(y);\n",
  "z = \(z);\n",
  "t = \(t);\n"
];
