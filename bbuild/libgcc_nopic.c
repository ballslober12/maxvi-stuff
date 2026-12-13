/*
 * libgcc_nopic.c - 64-bit helpers for the fixed-address MIPS-I build.
 *
 * The EGCS libgcc.a here was built PIC (its crt1 uses $gp), so linking it into
 * a non-PIC fixed-address binary fails with "linking PIC files with non-PIC
 * files" and R_MIPS_GOT16 overflows.  BusyBox/uClibc only need the integer
 * long-long helpers, so provide them compiled with the same flags as the rest
 * of the image.
 */
typedef unsigned long long u64;
typedef long long s64;

u64 __udivdi3(u64 n, u64 d)
{
	u64 q = 0, r = 0;
	int i;

	if (!d)
		return 0;
	for (i = 63; i >= 0; i--) {
		r = (r << 1) | ((n >> i) & 1);
		if (r >= d) {
			r -= d;
			q |= (u64)1 << i;
		}
	}
	return q;
}

u64 __umoddi3(u64 n, u64 d)
{
	u64 r = 0;
	int i;

	if (!d)
		return 0;
	for (i = 63; i >= 0; i--) {
		r = (r << 1) | ((n >> i) & 1);
		if (r >= d)
			r -= d;
	}
	return r;
}

s64 __divdi3(s64 n, s64 d)
{
	int neg = 0;

	if (n < 0) { n = -n; neg ^= 1; }
	if (d < 0) { d = -d; neg ^= 1; }
	return neg ? -(s64)__udivdi3((u64)n, (u64)d)
		   :  (s64)__udivdi3((u64)n, (u64)d);
}

s64 __moddi3(s64 n, s64 d)
{
	int neg = n < 0;
	u64 r = __umoddi3((u64)(neg ? -n : n), (u64)(d < 0 ? -d : d));

	return neg ? -(s64)r : (s64)r;
}

u64 __ashldi3(u64 v, int c) { return c >= 64 ? 0 : v << c; }
u64 __lshrdi3(u64 v, int c) { return c >= 64 ? 0 : v >> c; }
s64 __ashrdi3(s64 v, int c) { return c >= 64 ? (v < 0 ? -1 : 0) : v >> c; }
