// A generated name must not collide with an external name read later.
//
// Variables are interned by name, so the builder's alpha-rename of a shadowed
// local to `x__s` used to *be* the global `x__s` when that name was only read
// later in the body: value propagation then inlined the local's constant into
// the global read. The builder now reserves every spelling the function
// mentions before the first rename.
//
// `sf_shadow_external` is the minimal case; `sf_shadow_in_loop` puts the
// shadowing declaration inside a loop, so LoopUnroll's per-iteration renaming
// sees the same reserved set. The external value differs from the local's, so
// the twin differential sees the collision as a value change.
double x__s = 7.0;

//@cse
double sf_shadow_external(double a) {
    double x = a;
    {
        double x = 2.0;
        a = a + x;
    }
    return x + x__s;
}
double ref_shadow_external(double a) {
    double x = a;
    {
        double x = 2.0;
        a = a + x;
    }
    return x + x__s;
}

//@cse
double sf_shadow_in_loop(double a, int n) {
    double x = a;
    for (int i = 0; i < n; ++i) {
        double x = 2.0;
        a = a + x;
    }
    return x + x__s;
}
double ref_shadow_in_loop(double a, int n) {
    double x = a;
    for (int i = 0; i < n; ++i) {
        double x = 2.0;
        a = a + x;
    }
    return x + x__s;
}
