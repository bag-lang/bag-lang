# B1 static-rule fixtures (PROPOSED)

Additional hand-derived cases for [B1-CORE §4–§6](../../../docs/spec/B1-CORE.md), beyond the seed. They target rules the seed exercises only once, or the subtle cases:
- **Scoping:** duplicate parameters, a parameter named like a function, an inner block's names not visible afterwards.
- **Termination:** `if`/`else` where one branch falls through, an `else if` chain without a final `else`, statements after a terminating `if`/`else` or a nested block.
- **Operator typing:** each operator class applied to the wrong type.
- **Names and calls:** function names used as values or assignment targets, argument types and arity.
- **Others:** a duplicate `main`, `main` returning `bool`, literal range inside a larger expression, a non-`bool` `else if` condition.

Each `NNN-name.in` is syntactically valid, so the violation is purely static, and contains exactly one violation. Every file also defines `main`, so T009 can't mask the intended code. `NNN-name.expect` is `ok` or `reject CODE`, derived by hand. They are checked by `tools/b1/conformance.py` (group `check-static`).
