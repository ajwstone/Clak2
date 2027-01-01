% Solves STM32H7B0 fractional PLL factors (m, n, frac, p) for a 12.288 MHz HSE
% targeting 24.576 / 49.152 / 98.304 MHz audio kernel clocks under the < 80 MHz
% VOS2 ceiling and [128, 560] MHz VCO range.

var 1..63: m;
var 8..420: n;
var 2..128: p;
var 4.0..50.0: clock;
var 0..(2^13 - 1):frac;

function var float: n_with_fraction(var int:n, var int:frac) = 
  n + (frac / (2^13));
  
function var float: pll_out(var float:clock, var int:m, var int:n, var int:frac, var int:p) = 
  (((clock / m) * n_with_fraction(n, frac)) / p);
  

constraint clock = 12.288;
constraint (clock / m) >= 1;
constraint (clock / m) <= 16;
constraint (clock / m) * n_with_fraction(n, frac) >= 128;
constraint (clock / m) * n_with_fraction(n, frac) <= 560;
constraint pll_out(clock,m,n,frac,p) < 80;
constraint pll_out(clock,m,n,frac,p) in { 24.576,
                                          49.152, 98.304 };


solve maximize ((clock / m) * n_with_fraction(n, frac));

output [
  "clock=", show(clock), "\n",
  "m=", show(m), "\n",
  "n=", show(n), "\n",
  "frac=", show(frac), "\n",
  "p=", show(p), "\n",
  "final clock freq=", show(pll_out(clock,m,n,frac,p))
  ];


