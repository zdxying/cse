// `simplifyBraceInit=false` (the `-s` profile) must still parse brace
// initialization: the declared type is preserved as a cast instead of the whole
// region being skipped.
//
// The unmarked `ref_` twin keeps the original braces; verify_brace_init.cpp
// compares the optimized `sf_` values against it.

//@cse
double sf_brace_init(double a, unsigned int n) {
    unsigned int i{};
    double scale{2.0};
    double acc = a * scale;
    for (; i < n; ++i) {
        acc = acc + a;
    }
    return acc;
}

double ref_brace_init(double a, unsigned int n) {
    unsigned int i{};
    double scale{2.0};
    double acc = a * scale;
    for (; i < n; ++i) {
        acc = acc + a;
    }
    return acc;
}
