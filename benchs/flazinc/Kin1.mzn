% 定義常數 pi
float: pi = 3.141592653589793;

% 變數宣告 (0 到 2*pi)
var 0.0..2.0*pi: t1;
var 0.0..2.0*pi: t2;
var 0.0..2.0*pi: t3;
var 0.0..2.0*pi: t4;
var 0.0..2.0*pi: t5;
var 0.0..2.0*pi: t6;

% 約束條件 (對應原始方程)
% Eq 1
constraint -0.4077 + cos(t2)*cos(t6) + cos(t3)*cos(t6) + cos(t4)*cos(t6) 
           + cos(t5)*sin(t2)*sin(t6) - cos(t5)*sin(t3)*sin(t6) - cos(t5)*sin(t4)*sin(t6) = 0.0;

% Eq 2
constraint -1.9115 + cos(t5)*sin(t1) + cos(t1)*cos(t2)*sin(t5) 
           + cos(t1)*cos(t3)*sin(t5) + cos(t1)*cos(t4)*sin(t5) = 0.0;

% Eq 3
constraint -1.9791 + sin(t2)*sin(t5) + sin(t3)*sin(t5) + sin(t4)*sin(t5) = 0.0;

% Eq 4
constraint -4.0616 + 3.0*cos(t1)*cos(t2) + 2.0*cos(t1)*cos(t3) + cos(t1)*cos(t4) = 0.0;

% Eq 5
constraint -1.7172 + 3.0*cos(t2)*sin(t1) + 2.0*cos(t3)*sin(t1) + cos(t4)*sin(t1) = 0.0;

% Eq 6
constraint -3.9701 + 3.0*sin(t2) + 2.0*sin(t3) + sin(t4) = 0.0;

% 求解目標
solve satisfy;

% 輸出結果
output [
  "t1 = \(t1);\nt2 = \(t2);\nt3 = \(t3);\n",
  "t4 = \(t4);\nt5 = \(t5);\nt6 = \(t6);\n"
];
