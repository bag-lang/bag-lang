# B10 conformance material (proposed)

`general/` holds the frozen cases of [B10-GENERAL](../../docs/spec/B10-GENERAL.md), positive and negative, run through the evaluator, hosted C and native by [`tools/b10/b10_qualify.py`](../../tools/b10/b10_qualify.py), with the growth ladders and universal machine.

General-profile semantic fixtures will be added as each C packet defines an executable rule. They will not be counted as B10 acceptance evidence until the profile ADR is reviewed and the cross-implementation runs are bound to the tested source revision.

`c01-profile/001-bounded-heap-16m-plus-one.case` is a compatibility probe only. It confirms that the bounded profile still reports `Alloc.EXHAUSTED` one byte above its existing 16 MiB abstract heap. The three opt-in groups in `tools/b1/conformance.py` run its frozen outcome through the hosted C backend, independent evaluator and B9 native backend. These groups are outside the existing default CI tier registry.

The C-01 storage-growth spike is a standalone C++ architecture experiment. It is not language conformance and does not claim that any Bag-Lang backend has general-purpose storage.
