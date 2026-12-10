/-!
# Vex Doctor Safety Surface Ledger

Tracks the strict separation between style/intent diagnostics (which
`#intention("...")` may silence) and CVE/safety diagnostics (which
`#intention("...")` may NEVER silence), plus the explicit verification ledger.
-/

namespace VexDoctor

/-- Severity tier of a compiler diagnostic. -/
inductive DiagnosticTier where
  | styleIntent
  | safetyCve
  deriving DecidableEq, Repr

/-- Diagnostic categories enforced by `vexc`. -/
inductive DiagnosticCode where
  | emptyBody          -- [EMPTY]: empty anonymous function or method body
  | uaf                -- [UAF]: use-after-free
  | doubleFree         -- [DOUBLE-FREE]: duplicate deconstruct
  | nullDeref          -- [NULL]: nullability violation
  | boundsIndex        -- [INDEX]: negative or inverted slice/index bounds
  | divZero            -- [DIV-ZERO]: division/modulo by zero
  | shiftOob           -- [SHIFT]: negative or over-width bit shift
  | atomicMisuse       -- [ATOMIC]: invalid atomic type/cast
  | ffiHeader          -- [FFI-001]: unsafe extern header path
  | formatString       -- [FMT]: unsafe printf format or arity mismatch
  | visibility         -- [VIS]: private/internal access violation
  | primitiveRule      -- [PRIMITIVE]: invalid #primitive class shape
  | ctorRule           -- [CTOR]: disallowed constructor call
  deriving DecidableEq, Repr

/-- Maps each diagnostic code to its immutable tier. -/
def DiagnosticCode.tier : DiagnosticCode -> DiagnosticTier
  | .emptyBody     => .styleIntent
  | .uaf           => .safetyCve
  | .doubleFree    => .safetyCve
  | .nullDeref     => .safetyCve
  | .boundsIndex   => .safetyCve
  | .divZero       => .safetyCve
  | .shiftOob      => .safetyCve
  | .atomicMisuse  => .safetyCve
  | .ffiHeader     => .safetyCve
  | .formatString  => .safetyCve
  | .visibility    => .safetyCve
  | .primitiveRule => .safetyCve
  | .ctorRule      => .safetyCve

/-- Whether `#intention("...")` is allowed to suppress diagnostic `c`. -/
def canSuppressWithIntention (c : DiagnosticCode) : Bool :=
  decide (c.tier == .styleIntent)

/-- Hard law: `#intention` can NEVER suppress any `safetyCve` diagnostic. -/
theorem intention_never_suppresses_safety (c : DiagnosticCode)
    (h : c.tier = .safetyCve) :
    canSuppressWithIntention c = false := by
  simp [canSuppressWithIntention, h]

/-- Status of each compiler safety proof obligation in the surface ledger. -/
inductive GoalStatus where
  | proved
  | planned
  deriving DecidableEq, Repr

/-- Named safety obligation in the compiler verification ledger. -/
structure SurfaceGoal where
  id     : String
  module : String
  status : GoalStatus
  deriving Repr

/-- Explicit safety ledger ("every spot of blood has a named bandage"). -/
def safetyLedger : List SurfaceGoal :=
  [ { id := "DOC-001", module := "Lattice",            status := .proved  }
  , { id := "DOC-002", module := "GenerationalHandle", status := .proved  }
  , { id := "DOC-003", module := "SafetyLedger",       status := .proved  }
  , { id := "DOC-004", module := "AliasGraph",         status := .planned }
  , { id := "DOC-005", module := "CfgFixpoint",        status := .planned }
  , { id := "DOC-006", module := "HotcodeEscape",      status := .planned }
  , { id := "DOC-007", module := "PrimitiveLayout",    status := .planned }
  ]

end VexDoctor
