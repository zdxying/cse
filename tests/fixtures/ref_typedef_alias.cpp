// Alias-class regressions for the generic/safe profile.
//
// Without CSEConfig::noAlias (the default FreeLB profile sets it, `-s` and
// `--generic` clear it) two reference parameters may name the same object, and
// a typedef hides that: `using RealRef = double&;` written outside the region
// reaches the builder as the bare spelling `RealRef`, which carries no `&`.
// The old classifier called it a private local, so:
//
//   * CSE shared `y * 2` across `r = 5.0` and returned `2 * old` instead of
//     `old + new`;
//   * ValueProp copied `y` across the same write;
//   * LICM hoisted `y * 2` out of a loop that writes `r`;
//   * DCE deleted `r = 1.0` because `r` looked like ownerless storage (a
//     reference writes the caller's object).
//
// tests/verify/verify_alias_classes.cpp calls each `sf_` with arguments that
// are the *same* object and compares against the untouched `ref_` twin. A
// pointer typedef is covered too: `RealPtr` spelling a `double*` used to escape
// the pointer-root rule, so `p[0]` loads were shared across `q[0]` writes.

using RealRef = double&;
using RealPtr = double*;

// A plain (already classified) reference parameter and a typedef'd one, with a
// write through the sibling in between.
//@cse
double sf_ref_scalar(double& r, const double& y) {
    double a = y * 2.0;
    r = 5.0;
    double b = y * 2.0;
    return a + b;
}
double ref_ref_scalar(double& r, const double& y) {
    double a = y * 2.0;
    r = 5.0;
    double b = y * 2.0;
    return a + b;
}

//@cse
double sf_typedef_ref(RealRef r, const RealRef y) {
    double a = y * 2.0;
    r = 5.0;
    double b = y * 2.0;
    return a + b;
}
double ref_typedef_ref(RealRef r, const RealRef y) {
    double a = y * 2.0;
    r = 5.0;
    double b = y * 2.0;
    return a + b;
}

//@cse
double sf_typedef_ptr(RealPtr p, RealPtr q) {
    double a = p[0] * 2.0;
    q[0] = 5.0;
    double b = p[0] * 2.0;
    return a + b;
}
double ref_typedef_ptr(RealPtr p, RealPtr q) {
    double a = p[0] * 2.0;
    q[0] = 5.0;
    double b = p[0] * 2.0;
    return a + b;
}

// A store through a typedef'd reference is caller-visible; DCE must keep it.
//@cse
void sf_ref_store(RealRef r) { r = 1.0; }
void ref_ref_store(RealRef r) { r = 1.0; }

// Value propagation: `t` copies `y` before the write through `r`.
//@cse
double sf_ref_vp(RealRef r, const RealRef y) {
    double t = y;
    r = 5.0;
    return t + y;
}
double ref_ref_vp(RealRef r, const RealRef y) {
    double t = y;
    r = 5.0;
    return t + y;
}

// Loop-invariant motion: the loop writes `r`, so `y * 2` is not invariant when
// `r` and `y` may be the same object.
//@cse
double sf_ref_licm(RealRef r, const RealRef y, int n) {
    double s = 0.0;
    for (int i = 0; i < n; ++i) {
        s = s + y * 2.0;
        r = s;
    }
    return s;
}
double ref_ref_licm(RealRef r, const RealRef y, int n) {
    double s = 0.0;
    for (int i = 0; i < n; ++i) {
        s = s + y * 2.0;
        r = s;
    }
    return s;
}

// LoopUnroll must not inline a body-local initializer across a write that may
// alias the read. The loop is small enough to unroll; `t` is a body local.
//@cse
double sf_ref_unroll(double& r, const double& y) {
    double s = 0.0;
    for (int i = 0; i < 2; ++i) {
        double t = y * 2.0;
        r = 5.0;
        s = s + t;
    }
    return s;
}
double ref_ref_unroll(double& r, const double& y) {
    double s = 0.0;
    for (int i = 0; i < 2; ++i) {
        double t = y * 2.0;
        r = 5.0;
        s = s + t;
    }
    return s;
}

// A reference local declared through the typedef: `r = y` makes `r` and `y` the
// same storage even though the declaration spelling has no `&`.
//@cse
double sf_ref_local(RealRef y) {
    RealRef r = y;
    double t = y;
    r = 5.0;
    return t + y;
}
double ref_ref_local(RealRef y) {
    RealRef r = y;
    double t = y;
    r = 5.0;
    return t + y;
}
