% Use this editor as a MiniZinc scratch book
% Variables definition
array[1..10] of var -100000000.0..100000000.0: x;

% Constraints
% The first 9 equations follow a pattern: -11 + sum(x) + x[i] = 0
constraint forall(i in 1..9) (
    -11.0 + sum(j in 1..10)(x[j]) + x[i] = 0.0
);

% The 10th equation is the product of all variables
constraint -1.0 + product(i in 1..10)(x[i]) = 0.0;

% Solve statement
solve satisfy;

% Output format
output ["x = \(x);\n"];
