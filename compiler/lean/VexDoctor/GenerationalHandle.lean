/-!
# Generational Handle Safety Model

Models the 16-byte `{ u64 id; TData *ptr; }` handle invariant enforced by
`vex_runtime.c` (`vex_checked_handle` and `vex_arena_deconstruct`).
-/

namespace VexDoctor

/-- Runtime slot in an arena slab. -/
structure Slot where
  live : Bool
  gen  : Nat
  deriving DecidableEq, Repr

/-- 16-byte handle pointing at a slot with a captured generation stamp. -/
structure Handle where
  gen : Nat
  deriving DecidableEq, Repr

/-- Runtime handle check (`vex_checked_handle`). -/
def checkHandle (slot : Slot) (h : Handle) : Bool :=
  slot.live && decide (slot.gen == h.gen)

/-- Result of `deconstruct(h)` on a slot: marks slot dead and advances generation. -/
def deconstructSlot (slot : Slot) : Slot :=
  { live := false, gen := slot.gen + 1 }

/-- Reallocating a freed slot reuses memory with the incremented generation. -/
def reallocSlot (slot : Slot) : Slot :=
  { live := true, gen := slot.gen }

/-- A freshly minted handle for a live slot always passes `checkHandle`. -/
theorem live_handle_passes (g : Nat) :
    checkHandle { live := true, gen := g } { gen := g } = true := by
  simp [checkHandle]

/-- Use-after-free on a deconstructed slot always traps (`checkHandle = false`). -/
theorem use_after_free_always_traps (slot : Slot) (h : Handle) :
    checkHandle (deconstructSlot slot) h = false := by
  simp [checkHandle, deconstructSlot]

/-- Even after the slot is reallocated to a new object, the stale handle from
    before `deconstruct` still traps because its generation no longer matches. -/
theorem stale_handle_after_realloc_traps (g : Nat) :
    checkHandle (reallocSlot (deconstructSlot { live := true, gen := g })) { gen := g } = false := by
  simp [checkHandle, reallocSlot, deconstructSlot]

/-- Double-free check: a handle cannot pass validation after `deconstructSlot`. -/
theorem double_free_always_traps (slot : Slot) (h : Handle) :
    checkHandle (deconstructSlot slot) h = false :=
  use_after_free_always_traps slot h

end VexDoctor
