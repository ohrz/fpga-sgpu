# Fast normalization arithmetic

Inputs `v[0..2]` are signed 47-bit integers representing Q16 values.
Outputs are signed 18-bit Q16 unit coordinates and an unsigned 47-bit
length with the same fractional precision as the input. All operations below
use integers, except for construction of the constant lookup table.

1. Let `a[i] = abs(v[i])`, as unsigned magnitudes (including `abs(-2^46)`).
   Let `e = floor(log2(max(a))) - 15`, or `-15` for the zero vector.
   Scale each magnitude to `m[i] = a[i] >> e` for `e >= 0`, otherwise
   `m[i] = a[i] << -e`. Right shifts truncate.
2. Compute `s = m[0]^2 + m[1]^2 + m[2]^2`, `h = (s >= 2^32)`,
   and `t = s >> (2*h)`. The mantissa `t` represents a Q30 value in
   `[1,4)` for a nonzero vector.
3. Generate 49 endpoints `R[j] = round(131072 / sqrt(1 + j/16))`,
   `j = 0..48` (round to nearest, ties up). Each ROM entry stores the
   18-bit base `R[j]` and 12-bit slope `R[j] - R[j+1]`.
   Set `j = max(0, (t >> 26) - 16)` and `f = (t >> 16) & 1023`.
   The interpolated Q17 coefficient is
   `r = R[j] - (((R[j] - R[j+1]) * f + 512) >> 10)`.
4. Compute `u[i] = (m[i]*r + 2^(15+h)) >> (16+h)` and apply the original
   sign of `v[i]`. Rounding is nearest, away from zero at a tie.
5. Let `k = 32 + h - e`. The length is
   `min(2^47-1, (s*r + 2^(k-1)) >> k)`. Use at least 64 bits for
   the products and rounding. A zero input vector yields zero outputs.

The interface accepts one vector per clock with `valid_i`; `valid_o`
appears ten rising edges after acceptance. Reset discards in-flight values.
The output is meaningful only when `valid_o` is asserted.
