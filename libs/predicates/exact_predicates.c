/*
 * Robust adaptive geometric predicates for double-precision coordinates.
 *
 * Public domain. No copyright is claimed. See README.md for the source of the
 * algorithms.
 *
 * Each predicate first evaluates its determinant in floating point and returns
 * it when the magnitude exceeds a forward error bound, which settles the sign
 * of nearly every input. Otherwise the determinant is recomputed exactly as a
 * floating-point expansion: a sum of non-overlapping doubles ordered by
 * increasing magnitude, whose largest component carries the sign of the sum.
 *
 * Correctness needs IEEE 754 binary64 arithmetic with round-to-nearest-even
 * and no extended intermediate precision, no fused multiply-add contraction
 * and no value-changing optimisations.
 */

#include "exact_predicates.h"

#include <math.h>

#if defined(__FAST_MATH__)
#error "exact_predicates.c must not be compiled with fast-math: the error-free transformations rely on exact IEEE rounding"
#endif

#if defined(__FLT_EVAL_METHOD__) && __FLT_EVAL_METHOD__ != 0
#error "exact_predicates.c needs double expressions evaluated in double precision"
#endif

/* 2^-53: half an ulp of 1, the unit roundoff of binary64. */
static const double kEpsilon = 0x1p-53;
/* 2^27 + 1 splits a double into two 26-bit halves whose products are exact. */
static const double kSplitter = 134217729.0;

#define CCW_ERRBOUND_A ((3.0 + 16.0 * kEpsilon) * kEpsilon)
#define O3D_ERRBOUND_A ((7.0 + 56.0 * kEpsilon) * kEpsilon)
#define ICC_ERRBOUND_A ((10.0 + 96.0 * kEpsilon) * kEpsilon)

/* Expansion length bounds of the exact determinants below. */
#define MAX_DIFF 2
#define MAX_PRODUCT_2x2 8
#define MAX_MINOR 16
#define MAX_O3D_TERM 64
#define MAX_O3D 192
#define MAX_LIFT 16
#define MAX_ICC_TERM 512
#define MAX_ICC 1536

static void
two_sum(double a, double b, double* x, double* y)
{
    const double s = a + b;
    const double bvirt = s - a;
    const double avirt = s - bvirt;
    const double bround = b - bvirt;
    const double around = a - avirt;
    *x = s;
    *y = around + bround;
}

static void
two_diff(double a, double b, double* x, double* y)
{
    const double d = a - b;
    const double bvirt = a - d;
    const double avirt = d + bvirt;
    const double bround = bvirt - b;
    const double around = a - avirt;
    *x = d;
    *y = around + bround;
}

/* Requires |a| >= |b| or a == 0. */
static void
fast_two_sum(double a, double b, double* x, double* y)
{
    const double s = a + b;
    const double bvirt = s - a;
    *x = s;
    *y = b - bvirt;
}

static void
split(double a, double* hi, double* lo)
{
    const double c = kSplitter * a;
    const double abig = c - a;
    *hi = c - abig;
    *lo = a - *hi;
}

static void
two_product_presplit(double a, double b, double bhi, double blo, double* x, double* y)
{
    double ahi, alo;
    const double p = a * b;
    split(a, &ahi, &alo);
    {
        const double err1 = p - (ahi * bhi);
        const double err2 = err1 - (alo * bhi);
        const double err3 = err2 - (ahi * blo);
        *x = p;
        *y = (alo * blo) - err3;
    }
}

/* a - b as an expansion of at most two components; returns the length. */
static int
diff_expansion(double a, double b, double* h)
{
    double x, y;
    two_diff(a, b, &x, &y);
    if (y != 0.0) {
        h[0] = y;
        h[1] = x;
        return 2;
    }
    h[0] = x;
    return 1;
}

/* h = e + b. h may not alias e. Returns the length of h, at least 1. */
static int
grow_expansion_zeroelim(int elen, const double* e, double b, double* h)
{
    double q = b;
    int hindex = 0;
    int i;
    for (i = 0; i < elen; ++i) {
        double qnew, hh;
        two_sum(q, e[i], &qnew, &hh);
        q = qnew;
        if (hh != 0.0) {
            h[hindex++] = hh;
        }
    }
    if (q != 0.0 || hindex == 0) {
        h[hindex++] = q;
    }
    return hindex;
}

/*
 * h = e + f. h needs room for elen + flen components; scratch for as many.
 * Neither may alias e or f.
 */
static int
expansion_sum(int elen, const double* e, int flen, const double* f, double* h, double* scratch)
{
    double* cur = h;
    double* other = scratch;
    int len = elen;
    int i;
    for (i = 0; i < elen; ++i) {
        cur[i] = e[i];
    }
    if (len == 0) {
        cur[0] = 0.0;
        len = 1;
    }
    for (i = 0; i < flen; ++i) {
        double* tmp;
        if (f[i] == 0.0) {
            continue;
        }
        len = grow_expansion_zeroelim(len, cur, f[i], other);
        tmp = cur;
        cur = other;
        other = tmp;
    }
    if (cur != h) {
        for (i = 0; i < len; ++i) {
            h[i] = cur[i];
        }
    }
    return len;
}

/* h = e * b. h needs room for 2 * elen components and may not alias e. */
static int
scale_expansion_zeroelim(int elen, const double* e, double b, double* h)
{
    double bhi, blo, q, hh, product1, product0, sum;
    int hindex = 0;
    int i;
    split(b, &bhi, &blo);
    two_product_presplit(e[0], b, bhi, blo, &q, &hh);
    if (hh != 0.0) {
        h[hindex++] = hh;
    }
    for (i = 1; i < elen; ++i) {
        two_product_presplit(e[i], b, bhi, blo, &product1, &product0);
        two_sum(q, product0, &sum, &hh);
        if (hh != 0.0) {
            h[hindex++] = hh;
        }
        fast_two_sum(product1, sum, &q, &hh);
        if (hh != 0.0) {
            h[hindex++] = hh;
        }
    }
    if (q != 0.0 || hindex == 0) {
        h[hindex++] = q;
    }
    return hindex;
}

/*
 * h = e * f. h needs room for 2 * elen * flen components. The scratch buffers
 * need 2 * elen and 2 * elen * flen components respectively.
 */
static int
expansion_product(int elen, const double* e, int flen, const double* f, double* h, double* term, double* scratch)
{
    int len = 1;
    int i;
    h[0] = 0.0;
    for (i = 0; i < flen; ++i) {
        int tlen;
        if (f[i] == 0.0) {
            continue;
        }
        tlen = scale_expansion_zeroelim(elen, e, f[i], term);
        len = expansion_sum(len, h, tlen, term, scratch, scratch + len + tlen);
        {
            int k;
            for (k = 0; k < len; ++k) {
                h[k] = scratch[k];
            }
        }
    }
    return len;
}

static void
negate(int len, double* e)
{
    int i;
    for (i = 0; i < len; ++i) {
        e[i] = -e[i];
    }
}

/* a * d - b * c over two-component differences. h needs MAX_MINOR components. */
static int
minor2(int alen, const double* a, int dlen, const double* d, int blen, const double* b, int clen, const double* c, double* h)
{
    double left[MAX_PRODUCT_2x2], right[MAX_PRODUCT_2x2];
    double term[2 * MAX_DIFF], scratch[4 * MAX_PRODUCT_2x2];
    double sumScratch[MAX_MINOR];
    const int llen = expansion_product(alen, a, dlen, d, left, term, scratch);
    const int rlen = expansion_product(blen, b, clen, c, right, term, scratch);
    negate(rlen, right);
    return expansion_sum(llen, left, rlen, right, h, sumScratch);
}

static double
orient2d_exact(const double* pa, const double* pb, const double* pc)
{
    double acx[MAX_DIFF], bcy[MAX_DIFF], acy[MAX_DIFF], bcx[MAX_DIFF];
    double det[MAX_MINOR];
    const int acxlen = diff_expansion(pa[0], pc[0], acx);
    const int bcylen = diff_expansion(pb[1], pc[1], bcy);
    const int acylen = diff_expansion(pa[1], pc[1], acy);
    const int bcxlen = diff_expansion(pb[0], pc[0], bcx);
    const int len = minor2(acxlen, acx, bcylen, bcy, acylen, acy, bcxlen, bcx, det);
    return det[len - 1];
}

double
pred_orient2d(const double* pa, const double* pb, const double* pc)
{
    const double detleft = (pa[0] - pc[0]) * (pb[1] - pc[1]);
    const double detright = (pa[1] - pc[1]) * (pb[0] - pc[0]);
    const double det = detleft - detright;
    const double errbound = CCW_ERRBOUND_A * (fabs(detleft) + fabs(detright));
    if (det > errbound || -det > errbound) {
        return det;
    }
    return orient2d_exact(pa, pb, pc);
}

/* z * m where z is a difference expansion and m a minor. h needs MAX_O3D_TERM. */
static int
times_minor(int zlen, const double* z, int mlen, const double* m, double* h)
{
    double term[2 * MAX_MINOR];
    double scratch[2 * 2 * MAX_O3D_TERM];
    return expansion_product(mlen, m, zlen, z, h, term, scratch);
}

static double
orient3d_exact(const double* pa, const double* pb, const double* pc, const double* pd)
{
    double adx[MAX_DIFF], ady[MAX_DIFF], adz[MAX_DIFF];
    double bdx[MAX_DIFF], bdy[MAX_DIFF], bdz[MAX_DIFF];
    double cdx[MAX_DIFF], cdy[MAX_DIFF], cdz[MAX_DIFF];
    double mbc[MAX_MINOR], mca[MAX_MINOR], mab[MAX_MINOR];
    double ta[MAX_O3D_TERM], tb[MAX_O3D_TERM], tc[MAX_O3D_TERM];
    double ab[2 * MAX_O3D_TERM], det[MAX_O3D];
    double scratch[MAX_O3D];
    const int adxl = diff_expansion(pa[0], pd[0], adx);
    const int adyl = diff_expansion(pa[1], pd[1], ady);
    const int adzl = diff_expansion(pa[2], pd[2], adz);
    const int bdxl = diff_expansion(pb[0], pd[0], bdx);
    const int bdyl = diff_expansion(pb[1], pd[1], bdy);
    const int bdzl = diff_expansion(pb[2], pd[2], bdz);
    const int cdxl = diff_expansion(pc[0], pd[0], cdx);
    const int cdyl = diff_expansion(pc[1], pd[1], cdy);
    const int cdzl = diff_expansion(pc[2], pd[2], cdz);
    const int mbcl = minor2(bdxl, bdx, cdyl, cdy, cdxl, cdx, bdyl, bdy, mbc);
    const int mcal = minor2(cdxl, cdx, adyl, ady, adxl, adx, cdyl, cdy, mca);
    const int mabl = minor2(adxl, adx, bdyl, bdy, bdxl, bdx, adyl, ady, mab);
    const int tal = times_minor(adzl, adz, mbcl, mbc, ta);
    const int tbl = times_minor(bdzl, bdz, mcal, mca, tb);
    const int tcl = times_minor(cdzl, cdz, mabl, mab, tc);
    const int abl = expansion_sum(tal, ta, tbl, tb, ab, scratch);
    const int len = expansion_sum(abl, ab, tcl, tc, det, scratch);
    return det[len - 1];
}

double
pred_orient3d(const double* pa, const double* pb, const double* pc, const double* pd)
{
    const double adx = pa[0] - pd[0], ady = pa[1] - pd[1], adz = pa[2] - pd[2];
    const double bdx = pb[0] - pd[0], bdy = pb[1] - pd[1], bdz = pb[2] - pd[2];
    const double cdx = pc[0] - pd[0], cdy = pc[1] - pd[1], cdz = pc[2] - pd[2];
    const double bdxcdy = bdx * cdy, cdxbdy = cdx * bdy;
    const double cdxady = cdx * ady, adxcdy = adx * cdy;
    const double adxbdy = adx * bdy, bdxady = bdx * ady;
    const double det = adz * (bdxcdy - cdxbdy) + bdz * (cdxady - adxcdy) + cdz * (adxbdy - bdxady);
    const double permanent = (fabs(bdxcdy) + fabs(cdxbdy)) * fabs(adz)
        + (fabs(cdxady) + fabs(adxcdy)) * fabs(bdz)
        + (fabs(adxbdy) + fabs(bdxady)) * fabs(cdz);
    const double errbound = O3D_ERRBOUND_A * permanent;
    if (det > errbound || -det > errbound) {
        return det;
    }
    return orient3d_exact(pa, pb, pc, pd);
}

/* x * x + y * y over difference expansions. h needs MAX_LIFT components. */
static int
lift(int xlen, const double* x, int ylen, const double* y, double* h)
{
    double xx[MAX_PRODUCT_2x2], yy[MAX_PRODUCT_2x2];
    double term[2 * MAX_DIFF], scratch[4 * MAX_PRODUCT_2x2];
    double sumScratch[MAX_LIFT];
    const int xxl = expansion_product(xlen, x, xlen, x, xx, term, scratch);
    const int yyl = expansion_product(ylen, y, ylen, y, yy, term, scratch);
    return expansion_sum(xxl, xx, yyl, yy, h, sumScratch);
}

static int
lift_times_minor(int llen, const double* l, int mlen, const double* m, double* h)
{
    double term[2 * MAX_MINOR];
    double scratch[2 * MAX_ICC_TERM];
    return expansion_product(mlen, m, llen, l, h, term, scratch);
}

static double
incircle_exact(const double* pa, const double* pb, const double* pc, const double* pd)
{
    double adx[MAX_DIFF], ady[MAX_DIFF], bdx[MAX_DIFF], bdy[MAX_DIFF], cdx[MAX_DIFF], cdy[MAX_DIFF];
    double mbc[MAX_MINOR], mca[MAX_MINOR], mab[MAX_MINOR];
    double la[MAX_LIFT], lb[MAX_LIFT], lc[MAX_LIFT];
    double ta[MAX_ICC_TERM], tb[MAX_ICC_TERM], tc[MAX_ICC_TERM];
    double ab[2 * MAX_ICC_TERM], det[MAX_ICC];
    double scratch[MAX_ICC];
    const int adxl = diff_expansion(pa[0], pd[0], adx);
    const int adyl = diff_expansion(pa[1], pd[1], ady);
    const int bdxl = diff_expansion(pb[0], pd[0], bdx);
    const int bdyl = diff_expansion(pb[1], pd[1], bdy);
    const int cdxl = diff_expansion(pc[0], pd[0], cdx);
    const int cdyl = diff_expansion(pc[1], pd[1], cdy);
    const int mbcl = minor2(bdxl, bdx, cdyl, cdy, cdxl, cdx, bdyl, bdy, mbc);
    const int mcal = minor2(cdxl, cdx, adyl, ady, adxl, adx, cdyl, cdy, mca);
    const int mabl = minor2(adxl, adx, bdyl, bdy, bdxl, bdx, adyl, ady, mab);
    const int lal = lift(adxl, adx, adyl, ady, la);
    const int lbl = lift(bdxl, bdx, bdyl, bdy, lb);
    const int lcl = lift(cdxl, cdx, cdyl, cdy, lc);
    const int tal = lift_times_minor(lal, la, mbcl, mbc, ta);
    const int tbl = lift_times_minor(lbl, lb, mcal, mca, tb);
    const int tcl = lift_times_minor(lcl, lc, mabl, mab, tc);
    const int abl = expansion_sum(tal, ta, tbl, tb, ab, scratch);
    const int len = expansion_sum(abl, ab, tcl, tc, det, scratch);
    return det[len - 1];
}

double
pred_incircle(const double* pa, const double* pb, const double* pc, const double* pd)
{
    const double adx = pa[0] - pd[0], ady = pa[1] - pd[1];
    const double bdx = pb[0] - pd[0], bdy = pb[1] - pd[1];
    const double cdx = pc[0] - pd[0], cdy = pc[1] - pd[1];
    const double bdxcdy = bdx * cdy, cdxbdy = cdx * bdy;
    const double cdxady = cdx * ady, adxcdy = adx * cdy;
    const double adxbdy = adx * bdy, bdxady = bdx * ady;
    const double alift = adx * adx + ady * ady;
    const double blift = bdx * bdx + bdy * bdy;
    const double clift = cdx * cdx + cdy * cdy;
    const double det = alift * (bdxcdy - cdxbdy) + blift * (cdxady - adxcdy) + clift * (adxbdy - bdxady);
    const double permanent = (fabs(bdxcdy) + fabs(cdxbdy)) * alift
        + (fabs(cdxady) + fabs(adxcdy)) * blift
        + (fabs(adxbdy) + fabs(bdxady)) * clift;
    const double errbound = ICC_ERRBOUND_A * permanent;
    if (det > errbound || -det > errbound) {
        return det;
    }
    return incircle_exact(pa, pb, pc, pd);
}
