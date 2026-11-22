// A body-local function pointer used as a call callee. LoopUnroll must keep the
// loop rolled: renaming the local would change the callee atom the effect
// oracle compares, and `--verify` would report a dropped effect on correct
// code.

typedef double (*FP)(double);

double scale_by_two(double x) { return 2.0 * x; }

//@cse
double loop_callee_local(double x) {
    double acc = 0.0;
    for (int i = 0; i < 3; ++i) {
        FP fp = scale_by_two;
        acc = acc + fp(x);
    }
    return acc;
}
