/* lib-spfxd test — libm and complex regressions found by the audit:
 * Bessel jn/yn range and accuracy, quiet NaN handling, tgamma near
 * DBL_MIN, exp10 of tiny arguments, errno of fmod/remainder/fdim,
 * fma with an infinite addend, x87 expl/powl, binary128 coshl and the
 * Annex G special cases of csinh/ccosh/catanh.  Expected values are
 * correctly rounded (mpmath). */
#include <complex.h>
#include <errno.h>
#include <fenv.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "t.h"

/* calls go through volatile pointers so the compiler cannot expand them
 * inline (sqrt) or fold them */
static double (*volatile p_yn)(int, double) = yn;
static float (*volatile p_ynf)(int, float) = ynf;
static double (*volatile p_jn)(int, double) = jn;
static float (*volatile p_jnf)(int, float) = jnf;
static double (*volatile p_sqrt)(double) = sqrt;
static float (*volatile p_sqrtf)(float) = sqrtf;
static double (*volatile p_tgamma)(double) = tgamma;
static double (*volatile p_exp10)(double) = exp10;
static double (*volatile p_fma)(double, double, double) = fma;
static float (*volatile p_fmaf)(float, float, float) = fmaf;
static long double (*volatile p_fmal)(long double, long double, long double) = fmal;

static volatile double vnan = NAN;
static volatile float vnanf = NAN;

static int64_t ulps(double a, double b)
{
	int64_t ia, ib;
	memcpy(&ia, &a, 8);
	memcpy(&ib, &b, 8);
	if (ia < 0) ia = INT64_MIN - ia;
	if (ib < 0) ib = INT64_MIN - ib;
	return ia > ib ? ia - ib : ib - ia;
}

#define CLEAR() (errno = 0, feclearexcept(FE_ALL_EXCEPT))

static void close_to(const char *what, double got, double want, int64_t tol)
{
	CHECK(ulps(got, want) <= tol, "%s = %a, expected %a", what, got, want);
}

static void bessel(void)
{
	/* yn for n >= 2 below 2^-54 is finite down to ~2^-512 */
	CLEAR();
	double r = p_yn(2, 0x1p-55);
	CHECK(r == -0x1.45f306dc9c883p+110 && errno == 0 && !fetestexcept(FE_OVERFLOW), "yn(2, 2^-55) = %a errno %d", r, errno);
	r = p_yn(2, 1e-20);
	close_to("yn(2, 1e-20)", r, -0x1.2b5651531d66ap+133, 0);
	CLEAR();
	r = p_yn(3, 1e-100);
	CHECK(r == -0x1.e6b6f220dd8bdp+998 && errno == 0 && !fetestexcept(FE_OVERFLOW), "yn(3, 1e-100) = %a errno %d", r, errno);
	CLEAR();
	float rf = p_ynf(2, 1e-18f);
	CHECK(isfinite(rf) && fabsf(rf / -1.2732395e36f - 1) < 1e-6f && errno == 0, "ynf(2, 1e-18f) = %g errno %d", rf, errno);
	/* real overflow: -inf, ERANGE and the overflow exception */
	double ox[][2] = { { 2, 1e-200 }, { 3, 1e-150 }, { 30, 1e-15 }, { 2, 0x1p-600 }, { 1000, 1.0 } };
	for (int i = 0; i < 5; i++) {
		CLEAR();
		r = p_yn((int)ox[i][0], ox[i][1]);
		CHECK(r == -INFINITY && errno == ERANGE && fetestexcept(FE_OVERFLOW), "yn(%d, %g) = %a errno %d flags %#x",
		      (int)ox[i][0], ox[i][1], r, errno, fetestexcept(FE_ALL_EXCEPT));
	}
	CLEAR();
	r = p_yn(-3, 1e-200);
	CHECK(r == INFINITY && errno == ERANGE, "yn(-3, 1e-200) = %a", r);

	/* jn: Miller recurrence must not flush the recorded J_n to zero */
	close_to("jn(90, 0.5)", p_jn(90, 0.5), 0x1.00509f486e325p-639, 1);
	close_to("jn(110, 1)", p_jn(110, 1.0), 0x1.04ad24280c521p-702, 1);
	close_to("jn(140, 2)", p_jn(140, 2.0), 0x1.f79fb6f935ba7p-802, 1);
	/* jn: small x needs more than the leading series term */
	close_to("jn(2, 1e-4)", p_jn(2, 1e-4), 0x1.5798ee1e3afb4p-30, 1);
	close_to("jn(3, x)", p_jn(3, 0x1.9f62cd8ecd84p-13), 0x1.6c8c2e303a88cp-43, 1);
	close_to("jn(60, 0.001)", p_jn(60, 0.001), 0x1.e462befdad0acp-931, 1);
	r = p_jn(2147483647, 0.5);
	CHECK(r == 0, "jn(INT_MAX, 0.5) = %a", r);
	/* jn: huge n with x past the series range (the Miller start index
	 * overflowed int): the true values underflow, with the sign of
	 * (-1)^n for negative n */
	double big[][2] = { { 2147483647, 10.0 }, { 2147000000, 50.0 }, { 2147483647, 1e9 },
	                    { -2147483647, 5.0 }, { 2146000000, 10.0 } };
	for (int i = 0; i < 5; i++) {
		CLEAR();
		r = p_jn((int)big[i][0], big[i][1]);
		CHECK(r == 0 && signbit(r) == (i == 3) && errno == ERANGE && !fetestexcept(FE_INVALID),
		      "jn(%.0f, %g) = %a errno %d flags %#x", big[i][0], big[i][1], r, errno, fetestexcept(FE_ALL_EXCEPT));
	}
	CLEAR();
	r = p_jn(1 << 30, 0x1p-1074);
	CHECK(r == 0 && errno == ERANGE && !fetestexcept(FE_DIVBYZERO | FE_INVALID), "jn(2^30, 2^-1074) = %a flags %#x",
	      r, fetestexcept(FE_ALL_EXCEPT));
	CLEAR();
	float rf2 = p_jnf(2147483647, 10.0f);
	CHECK(rf2 == 0 && errno == ERANGE && !fetestexcept(FE_INVALID), "jnf(INT_MAX, 10) = %a", (double)rf2);
	/* jn: no false underflow where x is close to n */
	close_to("jn(2000, 2000)", p_jn(2000, 2000.0), 0x1.22d6bd8faf58ep-5, 2);
	close_to("jn(2000, 1999.5)", p_jn(2000, 1999.5), 0x1.1841bac1c00c4p-5, 2);
}

static void nan_quiet(void)
{
	volatile double d;
	volatile float f;
	struct { const char *name; int which; } t[] = {
		{ "sqrt", 0 }, { "sqrtf", 1 }, { "sinf", 2 }, { "expf", 3 }, { "exp2f", 4 }, { "erff", 5 },
		{ "tanhf", 6 }, { "powf", 7 }, { "hypotf", 8 }, { "scalbnf", 9 }, { "cosf", 10 }, { "logf", 11 },
	};
	for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
		CLEAR();
		switch (t[i].which) {
		case 0: d = p_sqrt(vnan); break;
		case 1: f = p_sqrtf(vnanf); break;
		case 2: f = sinf(vnanf); break;
		case 3: f = expf(vnanf); break;
		case 4: f = exp2f(vnanf); break;
		case 5: f = erff(vnanf); break;
		case 6: f = tanhf(vnanf); break;
		case 7: f = powf(vnanf, 2.0f); break;
		case 8: f = hypotf(vnanf, 1.0f); break;
		case 9: f = scalbnf(vnanf, 3); break;
		case 10: f = cosf(vnanf); break;
		case 11: f = logf(vnanf); break;
		}
		CHECK(!fetestexcept(FE_INVALID) && errno == 0, "%s(NaN) raised invalid or set errno %d", t[i].name, errno);
	}
	(void)d;
	(void)f;
	/* a negative argument still is a domain error */
	CLEAR();
	d = p_sqrt(-1.0);
	CHECK(isnan(d) && fetestexcept(FE_INVALID) && errno == EDOM, "sqrt(-1)");
	CLEAR();
	f = p_sqrtf(-1.0f);
	CHECK(isnan(f) && fetestexcept(FE_INVALID) && errno == EDOM, "sqrtf(-1)");
}

static void gamma_exp10(void)
{
	/* normal results just above DBL_MIN: no range error */
	double xs[][2] = {
		{ -0x1.55283f1952508p+7, -0x1.06609e80173cbp-1022 },
		{ -0x1.55p+7, -0x1.7d2374dfcda7ap-1022 },
		{ -0x1.55e97ad833d2fp+7, -0x1.09230c9382fa4p-1022 },
	};
	for (int i = 0; i < 3; i++) {
		CLEAR();
		double r = p_tgamma(xs[i][0]);
		CHECK(r == xs[i][1] && errno == 0 && !fetestexcept(FE_UNDERFLOW), "tgamma(%a) = %a errno %d", xs[i][0], r, errno);
	}
	/* a subnormal result still is an underflow */
	CLEAR();
	double r = p_tgamma(-174.5);
	CHECK(r < 0 && r > -DBL_MIN && errno == ERANGE && fetestexcept(FE_UNDERFLOW), "tgamma(-174.5) = %a", r);

	/* exp10 of tiny x: the first-order term is x ln10, not x */
	close_to("exp10(-0x1.e9327d2743e97p-55)", p_exp10(-0x1.e9327d2743e97p-55), 0x1.fffffffffffffp-1, 0);
	close_to("exp10(-0x1.8p-55)", p_exp10(-0x1.8p-55), 0x1.fffffffffffffp-1, 0);
	close_to("exp10(0x1.f8p-55)", p_exp10(0x1.f8p-55), 0x1.0000000000001p+0, 0);
	close_to("exp10(0x1p-60)", p_exp10(0x1p-60), 1.0, 0);
	fesetround(FE_UPWARD);
	r = p_exp10(0x1p-60);
	fesetround(FE_TONEAREST);
	CHECK(r == 0x1.0000000000001p+0, "exp10(2^-60) upward = %a", r);
}

static void errno_cases(void)
{
	volatile double inf = INFINITY, z = 0.0;
	volatile float inff = INFINITY, zf = 0.0f;
	int q;
	CLEAR(); CHECK(isnan(fmod(inf, z)) && errno == EDOM, "fmod(inf, 0) errno %d", errno);
	CLEAR(); CHECK(isnan(fmod(-inf, -z)) && errno == EDOM, "fmod(-inf, -0) errno %d", errno);
	CLEAR(); CHECK(isnan(remainder(-inf, z)) && errno == EDOM, "remainder(-inf, 0) errno %d", errno);
	CLEAR(); CHECK(isnan(remquo(inf, z, &q)) && errno == EDOM, "remquo(inf, 0) errno %d", errno);
	CLEAR(); CHECK(isnan(fmodf(inff, zf)) && errno == EDOM, "fmodf(inf, 0) errno %d", errno);
	CLEAR(); CHECK(isnan(remainderf(inff, zf)) && errno == EDOM, "remainderf(inf, 0) errno %d", errno);
	CLEAR(); CHECK(isnan(fmod(inf, 1.0)) && errno == EDOM, "fmod(inf, 1)");
	CLEAR(); CHECK(isnan(fmod(1.0, z)) && errno == EDOM, "fmod(1, 0)");
	/* the long double versions too: inf * 0 is a NaN, which must not
	 * keep errno from being set */
	volatile long double infl = INFINITY, zl = 0.0L;
	CLEAR(); CHECK(isnan(fmodl(infl, zl)) && errno == EDOM && fetestexcept(FE_INVALID), "fmodl(inf, 0) errno %d", errno);
	CLEAR(); CHECK(isnan(fmodl(-infl, -zl)) && errno == EDOM, "fmodl(-inf, -0) errno %d", errno);
	CLEAR(); CHECK(isnan(remainderl(infl, zl)) && errno == EDOM, "remainderl(inf, 0) errno %d", errno);
	CLEAR(); CHECK(isnan(remquol(infl, zl, &q)) && errno == EDOM, "remquol(inf, 0) errno %d", errno);
	CLEAR(); CHECK(isnan(fmodl(infl, 1.0L)) && errno == EDOM, "fmodl(inf, 1)");
	CLEAR(); CHECK(isnan(fmodl(1.0L, zl)) && errno == EDOM, "fmodl(1, 0)");
	CLEAR(); CHECK(isnan(remquol(1.0L, zl, &q)) && errno == EDOM, "remquol(1, 0)");

	volatile double big = DBL_MAX;
	volatile float bigf = FLT_MAX;
	volatile long double bigl = LDBL_MAX;
	CLEAR();
	double r = fdim(big, -big);
	CHECK(r == INFINITY && errno == ERANGE && fetestexcept(FE_OVERFLOW), "fdim overflow errno %d", errno);
	CLEAR();
	float rf = fdimf(bigf, -bigf);
	CHECK(rf == INFINITY && errno == ERANGE, "fdimf overflow errno %d", errno);
	CLEAR();
	long double rl = fdiml(bigl, -bigl);
	CHECK(rl == INFINITY && errno == ERANGE, "fdiml overflow errno %d", errno);
	/* exact infinities are not range errors */
	CLEAR();
	r = fdim(inf, 1.0);
	CHECK(r == INFINITY && errno == 0, "fdim(inf, 1) errno %d", errno);
	CLEAR();
	r = fdim(1.0, -inf);
	CHECK(r == INFINITY && errno == 0, "fdim(1, -inf) errno %d", errno);
}

static void fma_inf(void)
{
	CLEAR();
	double r = p_fma(0x1p1023, 2.0, -INFINITY);
	CHECK(r == -INFINITY && !fetestexcept(FE_INVALID | FE_OVERFLOW), "fma(2^1023, 2, -inf) = %a", r);
	CLEAR();
	r = p_fma(-0x1p1023, 2.0, INFINITY);
	CHECK(r == INFINITY && !fetestexcept(FE_INVALID | FE_OVERFLOW), "fma(-2^1023, 2, inf) = %a", r);
	CLEAR();
	float rf = p_fmaf(0x1p127f, 2.0f, -INFINITY);
	CHECK(rf == -INFINITY && !fetestexcept(FE_INVALID | FE_OVERFLOW), "fmaf = %a", rf);
	CLEAR();
	long double rl = p_fmal(LDBL_MAX, 2.0L, -INFINITY);
	CHECK(rl == -INFINITY && !fetestexcept(FE_INVALID | FE_OVERFLOW), "fmal = %La", rl);
	/* genuine invalid cases stay invalid */
	CLEAR();
	r = p_fma(INFINITY, 2.0, -INFINITY);
	CHECK(isnan(r) && fetestexcept(FE_INVALID), "fma(inf, 2, -inf)");
	CLEAR();
	r = p_fma(INFINITY, 0.0, 1.0);
	CHECK(isnan(r) && fetestexcept(FE_INVALID), "fma(inf, 0, 1)");
}

static void ldouble(void)
{
	volatile long double h = 0x1p16352L, one = 1.0L;
	CLEAR();
	long double r = expl(h);
	CHECK(r == INFINITY && errno == ERANGE && !fetestexcept(FE_INVALID), "expl(2^16352) = %La", r);
	CLEAR();
	r = expl(-h);
	CHECK(r == 0 && !signbit(r) && errno == ERANGE && !fetestexcept(FE_INVALID), "expl(-2^16352) = %La", r);
	CLEAR();
	r = expl(LDBL_MAX);
	CHECK(r == INFINITY && !fetestexcept(FE_INVALID), "expl(LDBL_MAX) = %La", r);
	r = coshl(2 * h);
	CHECK(r == INFINITY, "coshl(2^16353) = %La", r);
	r = sinhl(-2 * h);
	CHECK(r == -INFINITY, "sinhl(-2^16353) = %La", r);
	r = expl(11356.0L);
	CHECK(isfinite(r) && r > 0x1p16383L, "expl(11356) = %La", r);

	CLEAR();
	r = powl(-one, 0x1p80L);
	CHECK(r == 1.0L && errno == 0, "powl(-1, 2^80) = %La errno %d", r, errno);
	CLEAR();
	r = powl(-one, -0x1p80L);
	CHECK(r == 1.0L && errno == 0, "powl(-1, -2^80) = %La errno %d", r, errno);
	r = powl(-one, 0x1p100L);
	CHECK(r == 1.0L, "powl(-1, 2^100) = %La", r);
	r = powl(-one, 3.0L);
	CHECK(r == -1.0L, "powl(-1, 3) = %La", r);

	/* cosh has no linear term */
	volatile long double t1 = 0x1p-60L, t2 = 1e-20L, t3 = -0x1.e7c9p-58L;
	CHECK(coshl(t1) == 1.0L, "coshl(2^-60) = %La", coshl(t1));
	CHECK(coshl(t2) == 1.0L, "coshl(1e-20) = %La", coshl(t2));
	CHECK(coshl(t3) == 1.0L, "coshl(-0x1.e7c9p-58) = %La", coshl(t3));
}

static double complex CPX(double re, double im)
{
	double complex z;
	__real__ z = re;
	__imag__ z = im;
	return z;
}

static long double complex CPXL(long double re, long double im)
{
	long double complex z;
	__real__ z = re;
	__imag__ z = im;
	return z;
}
static int same(double a, double b)
{
	return (isnan(a) && isnan(b)) || (a == b && signbit(a) == signbit(b));
}
#define CHECK_C(expr, wre, wim) do { CLEAR(); double complex _w = (expr); \
	CHECK(same(creal(_w), (wre)) && same(cimag(_w), (wim)) && !fetestexcept(FE_INVALID), \
	      "%s = (%a, %a) flags %#x", #expr, creal(_w), cimag(_w), fetestexcept(FE_ALL_EXCEPT)); } while (0)

static void cplx(void)
{
	double inf = INFINITY, pio2 = 0x1.921fb54442d18p0;
	/* csinh(-inf + iy) = -inf cis y: Re has the sign of -cos y */
	CHECK_C(csinh(CPX(-inf, 1.0)), -inf, inf);
	CHECK_C(csinh(CPX(-inf, 2.0)), inf, inf);
	CHECK_C(csinh(CPX(inf, 2.0)), -inf, inf);
	CHECK_C(csin(CPX(1.0, inf)), inf, inf);
	CHECK_C(csinhf((float complex)CPX(-inf, 1.0)), -inf, inf);
	CHECK_C(csinhl(CPXL(-inf, 1.0)), -inf, inf);
	/* ccosh(+-inf + i0) = +inf + i(+-0) */
	CHECK_C(ccosh(CPX(inf, 0.0)), inf, 0.0);
	CHECK_C(ccosh(CPX(-inf, 0.0)), inf, -0.0);
	CHECK_C(ccosh(CPX(-inf, -0.0)), inf, 0.0);
	CHECK_C(ccos(CPX(0.0, inf)), inf, -0.0);
	CHECK_C(ccoshl(CPXL(inf, 0.0)), inf, 0.0);
	CHECK_C(ccosh(CPX(-2.0, 0.0)), cosh(-2.0), -0.0);
	/* NaN + i0 keeps the zero */
	CLEAR();
	double complex w = csinh(CPX(NAN, 0.0));
	CHECK(isnan(creal(w)) && cimag(w) == 0 && !signbit(cimag(w)), "csinh(NaN + i0) = (%a, %a)", creal(w), cimag(w));
	w = csinh(CPX(NAN, -0.0));
	CHECK(isnan(creal(w)) && cimag(w) == 0 && signbit(cimag(w)), "csinh(NaN - i0) = (%a, %a)", creal(w), cimag(w));
	w = ccosh(CPX(NAN, 0.0));
	CHECK(isnan(creal(w)) && cimag(w) == 0, "ccosh(NaN + i0) = (%a, %a)", creal(w), cimag(w));
	/* catanh(+-inf +- i inf) = +-0 +- i pi/2 */
	CHECK_C(catanh(CPX(inf, inf)), 0.0, pio2);
	CHECK_C(catanh(CPX(-inf, -inf)), -0.0, -pio2);
	CHECK_C(catanh(CPX(inf, -inf)), 0.0, -pio2);
	CHECK_C(catanh(CPX(5.0, inf)), 0.0, pio2);
	CHECK_C(catan(CPX(inf, inf)), pio2, 0.0);
	CLEAR();
	long double complex wl = catanhl(CPXL(INFINITY, INFINITY));
	CHECK(creall(wl) == 0 && !signbit(creall(wl)) && fabsl(cimagl(wl) - 1.5707963267948966192L) < 1e-15L
	      && !fetestexcept(FE_INVALID), "catanhl(inf + i inf) = (%La, %La)", creall(wl), cimagl(wl));
	/* no spurious overflow for |Re z| > 710 when a component is finite */
	w = ccosh(CPX(0x1.671a0cf8a5f78p+9, 0x1.d12fc41e32357p-15));
	CHECK(creal(w) == inf && ulps(cimag(w), 0x1.01d6a42aa366ep+1021) <= 2, "ccosh(718 + i 5.5e-5) = (%a, %a)", creal(w), cimag(w));
	w = csinh(CPX(745.0, 1.5707963267948966));
	CHECK(ulps(creal(w), 0x1.ee53b10aa0f5ep+1019) <= 2 && cimag(w) == inf, "csinh(745 + i pi/2) = (%a, %a)", creal(w), cimag(w));
	w = csinh(CPX(-745.0, 1.5707963267948966));
	CHECK(ulps(creal(w), -0x1.ee53b10aa0f5ep+1019) <= 2 && cimag(w) == inf, "csinh(-745 + i pi/2) = (%a, %a)", creal(w), cimag(w));
	w = ccosh(CPX(-745.0, 1.5707963267948966));
	CHECK(ulps(creal(w), 0x1.ee53b10aa0f5ep+1019) <= 2 && cimag(w) == -inf, "ccosh(-745 + i pi/2) = (%a, %a)", creal(w), cimag(w));
	w = csin(CPX(1.5707963267948966, 745.0));
	CHECK(creal(w) == inf && ulps(cimag(w), 0x1.ee53b10aa0f5ep+1019) <= 2, "csin(pi/2 + 745i) = (%a, %a)", creal(w), cimag(w));
	wl = csinhl(CPXL(-19271.0L, 0x1p-11570L));
	CHECK(creall(wl) == -INFINITY && fabsl(cimagl(wl) / 1.1772831539742409085e+4886L - 1) < 1e-15L,
	      "csinhl(-19271 + i 2^-11570) = (%La, %La)", creall(wl), cimagl(wl));
	/* e^|x| / 2 is applied in more than two factors when needed: the
	 * results are finite up to |x| ~ 1454 for Im = 2^-1074 */
	volatile double tiny = 0x1p-1074;
	double xs[] = { 715.0, 1419.6, 1430.0, 1450.0 };
	double want[] = { 0x1.70ddc6ca2694bp-44, 0x1.09017b2815ed8p+973, 0x1.09bf2dd30127bp+988, 0x1.e04e460d5f564p+1016 };
	for (int i = 0; i < 4; i++) {
		CLEAR();
		w = csinh(CPX(xs[i], tiny));
		CHECK(creal(w) == inf && ulps(cimag(w), want[i]) <= 2, "csinh(%g + i 2^-1074) = (%a, %a)", xs[i], creal(w), cimag(w));
		w = ccosh(CPX(-xs[i], tiny));
		CHECK(creal(w) == inf && ulps(cimag(w), -want[i]) <= 2, "ccosh(-%g + i 2^-1074) = (%a, %a)", xs[i], creal(w), cimag(w));
		w = csin(CPX(tiny, xs[i]));
		CHECK(ulps(creal(w), want[i]) <= 2 && cimag(w) == inf, "csin(2^-1074 + %gi) = (%a, %a)", xs[i], creal(w), cimag(w));
		w = ccos(CPX(tiny, xs[i]));
		CHECK(creal(w) == inf && ulps(cimag(w), -want[i]) <= 2, "ccos(2^-1074 + %gi) = (%a, %a)", xs[i], creal(w), cimag(w));
		w = cexp(CPX(xs[i], tiny));
		CHECK(creal(w) == inf && ulps(cimag(w), 2 * want[i]) <= 2, "cexp(%g + i 2^-1074) = (%a, %a)", xs[i], creal(w), cimag(w));
	}
	volatile long double tinyl = LDBL_TRUE_MIN;
	wl = csinhl(CPXL(22750.0L, tinyl));
#if LDBL_MANT_DIG == 64
	long double wantl = 2.885058403170003641264302e+4929L;
#else
	long double wantl = 5.124893226540201214306162e+4914L;
#endif
	CHECK(creall(wl) == INFINITY && fabsl(cimagl(wl) / wantl - 1) < 1e-15L,
	      "csinhl(22750 + i LDBL_TRUE_MIN) = (%La, %La)", creall(wl), cimagl(wl));
	/* where sinh and cosh are finite, the results are their products
	 * with cos y and sin y */
	volatile double ax = 0x1.60e0bfc64b5b2p+9, ay = 0x1.5835a471b06b4p+1;
	w = csinh(CPX(ax, ay));
	CHECK(ulps(cimag(w), 0x1.fed94a88691f4p+1015) <= 1, "Im csinh(705.76 + 2.69i) = %a", cimag(w));
	w = csinh(CPX(710.0, tiny));
	CHECK(creal(w) == 0x1.3e21a464507f9p+1023, "Re csinh(710 + i 2^-1074) = %a", creal(w));
#if LDBL_MANT_DIG == 64
	volatile long double alx = 0xa.b4e329a55dc6535p+9L, aly = 0x9.0fea0c8a1fd4191p-2L;
	wl = csinhl(CPXL(alx, aly));
	long double wl1 = -0xe.c8297000dc44768p+7903L;
	CHECK(creall(wl) == wl1 || creall(wl) == nextafterl(wl1, 0) || creall(wl) == nextafterl(wl1, -INFINITY),
	      "Re csinhl(5481.8 + 2.26i) = %La", creall(wl));
#endif
	/* moderate arguments are unchanged */
	w = csinh(CPX(2.0, 1.0));
	CHECK(ulps(creal(w), sinh(2.0) * cos(1.0)) <= 2 && ulps(cimag(w), cosh(2.0) * sin(1.0)) <= 2, "csinh(2 + i)");
}

int main(void)
{
	bessel();
	nan_quiet();
	gamma_exp10();
	errno_cases();
	fma_inf();
	ldouble();
	cplx();
	return DONE();
}
