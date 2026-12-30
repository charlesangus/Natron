// The share of the way an exponential ease covers in one step, 1 - e^(-x), for the pyro kernels that
// mirror the CPU's double-precision std::exp.
//
// A module: kernels import it, and it declares no bindings and no entry points.

// In float, 1 - exp(-x) loses the low bits of exp(-x) near 1 to cancellation, an absolute error of a
// few 1e-8 whatever x is; scaled by a wind target of order 1 that alone breaks the 1e-4 parity with
// the CPU on faces whose velocity ends near 0. Below 1 the Taylor series in Horner form keeps a
// relative error near float epsilon; its first omitted term, x^11 / 11!, is under 3e-8 there.
float pyroEase(float x)
{
    float r = 1.0 - exp(-x);
    if (abs(x) < 1.0) {
        float h = 1.0 - x * (1.0 / 10.0);
        h = 1.0 - x * (1.0 / 9.0) * h;
        h = 1.0 - x * (1.0 / 8.0) * h;
        h = 1.0 - x * (1.0 / 7.0) * h;
        h = 1.0 - x * (1.0 / 6.0) * h;
        h = 1.0 - x * (1.0 / 5.0) * h;
        h = 1.0 - x * (1.0 / 4.0) * h;
        h = 1.0 - x * (1.0 / 3.0) * h;
        h = 1.0 - x * (1.0 / 2.0) * h;
        r = x * h;
    }
    return r;
}
