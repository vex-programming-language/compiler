/-!
# Vex Doctor Liveness Lattice

Formalizes the 4-state handle liveness join-semilattice used by `doctor`
(`vex_check.c`) across control-flow merges (`if`/`else`, `switch`, loops).
-/

namespace VexDoctor

/-- Abstract liveness state of an arena-backed 16-byte handle. -/
inductive Liveness where
  | uninit
  | alive
  | deconstructed
  | maybeDead
  deriving DecidableEq, Repr

/-- Lattice join at control-flow merge points. -/
def Liveness.join : Liveness -> Liveness -> Liveness
  | .uninit, x => x
  | x, .uninit => x
  | .alive, .alive => .alive
  | .deconstructed, .deconstructed => .deconstructed
  | _, _ => .maybeDead

/-- Whether a handle in state `s` is statically safe to dereference or pass. -/
def Liveness.canUse : Liveness -> Bool
  | .alive => true
  | _ => false

/-- Whether calling `deconstruct(x)` in state `s` is statically safe. -/
def Liveness.canDeconstruct : Liveness -> Bool
  | .alive => true
  | _ => false

theorem Liveness.join_comm (a b : Liveness) : a.join b = b.join a := by
  cases a <;> cases b <;> rfl

theorem Liveness.join_idem (a : Liveness) : a.join a = a := by
  cases a <;> rfl

theorem Liveness.join_assoc (a b c : Liveness) :
    (a.join b).join c = a.join (b.join c) := by
  cases a <;> cases b <;> cases c <;> rfl

/-- Merging an `alive` branch with a `deconstructed` branch yields `maybeDead`,
    never `alive` (closes the branch-UAF soundness hole). -/
theorem Liveness.join_alive_deconstructed :
    Liveness.alive.join Liveness.deconstructed = Liveness.maybeDead := rfl

/-- If either branch deconstructed the handle, the joined state cannot be used. -/
theorem Liveness.deconstructed_branch_blocks_use (other : Liveness) :
    (Liveness.deconstructed.join other).canUse = false := by
  cases other <;> rfl

/-- If either branch deconstructed the handle, the joined state cannot be
    deconstructed again without triggering `[DOUBLE-FREE]`. -/
theorem Liveness.deconstructed_branch_blocks_deconstruct (other : Liveness) :
    (Liveness.deconstructed.join other).canDeconstruct = false := by
  cases other <;> rfl

end VexDoctor
