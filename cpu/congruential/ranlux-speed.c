#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* RANLUX (M. Lüscher, "A portable high-quality random number generator for
   lattice field theory simulations", Comput. Phys. Commun. 79(1), pp. 100-110,
   1994; F. James, "RANLUX: A Fortran implementation of the high-quality
   pseudorandom number generator of Lüscher", ibid., pp. 111-114): Marsaglia
   and Zaman's subtract-with-borrow generator

       x_n = x_{n-10} - x_{n-24} - c_{n-1} mod 2^24,

   where c_n is 1 if the difference is negative, and 0 otherwise, returning 24
   elements of the sequence out of every P (the "luxury"). James's luxury
   levels 1, 2, 3, and 4, which are those of ROOT's TRandom1, are P = 48, 97,
   223, and 389 (level 0 is P = 24, that is, no decimation); P = 223 is also
   ranlux of the GNU Scientific Library, and P = 389 its ranlux389. The
   generator is essentially an MCG with modulus 2^576 - 2^240 + 1.

   Written one after the other, lowest bits first, the elements form a stream
   of bits, and the recurrence is a subtraction with borrow between two parts
   of the stream: the bits starting at a position are those starting 240 bits
   before minus those starting 576 bits before, and the borrows c_n are just
   the borrows that the subtraction propagates. So we compute the stream a
   64-bit word at a time, keeping its ten most recent words: the next word is
   the difference between 64 bits spanning the fourth and the third most
   recent words (240 = 3 * 64 + 48) and the ninth most recent word, and it
   replaces the tenth one. As a word is needed four words after it has been
   computed, three words are computed by a chain of subtractions with borrow
   of the CPU; the borrow must then be saved, as shifts modify the flags.

   A block of P elements is 3 * P bytes: for each block we compute 3 * P / 8
   words, and one more word when the remaining bytes of the blocks accumulate
   to a word. The 24 outputs of a block are 72 bytes, that is, exactly nine
   64-bit words, which we read from the ten most recent words, starting from
   one to eight bytes after their beginning: no generated bit is wasted.

   Common implementations compute instead an element at a time: on the AMD
   EPYC 9R45 used for the timings, depending on the luxury level, this code is
   roughly from 20 to 25 times faster than ranlux.c of the GNU Scientific
   Library when both are compiled by GCC, and from 5 to 9 times when both are
   compiled by Clang (which generates much faster code for ranlux.c), and it
   is roughly from 30 to 40 times faster than ROOT's TRandom1.

   The state is initialized as James does with his default seed, 314159265, so
   for P = 223 and P = 389 the words returned are the 24-bit outputs of ROOT's
   RanluxppCompatEngineJamesP3 and RanluxppCompatEngineJamesP4 (that is, of
   gsl_rng_ranlux and gsl_rng_ranlux389) with their default seed, packed, the
   first one in the lowest bits. ROOT's TRandom1 generates the same sequence at
   all four levels, but it initializes the state in a different way, and it
   adds further bits to the outputs smaller than 2^-12. */

#ifndef P
#error "Define P, the luxury (24 elements of the sequence are returned out of every P)"
#endif

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "The outputs are read at byte offsets: this code is for little-endian CPUs"
#endif

/* The number of whole words in the 3 * P bytes of a block. */
#define WORDS (3 * P / 8)

/* The ten most recent words of the stream, oldest first, the borrow, the
   address of the current outputs (from one to eight bytes after x), and the
   index of the next word to return. */
static uint64_t x[10];
static bool c;
static const char *out = (const char *)x + 8;
static int pos;

/* Computes a - b - *borrow, updating *borrow: compilers turn consecutive calls
   into a chain of sbb instructions. */
static inline uint64_t sbb(const uint64_t a, const uint64_t b, bool * const borrow) {
	uint64_t t, r;
	const bool b0 = __builtin_sub_overflow(a, b, &t);
	const bool b1 = __builtin_sub_overflow(t, (uint64_t)*borrow, &r);
	*borrow = b0 | b1;
	return r;
}

/* The 64 bits starting 240 bits before a word: the upper 48 bits of the word
   lo preceding it by four words, and the lower 16 bits of the word hi
   following lo. */
#define SHIFT(lo, hi) ((lo) >> 16 | (hi) << 48)

/* Advances the stream by a block. The function is not inlined, so that all
   registers are available to it: once it is inlined in the loop of the harness,
   depending on the CPU it is tuning for, GCC may keep the borrow in memory
   between a chain of subtractions and the next one, which doubles the time. */
__attribute__((noinline)) static void refill(void) {
	uint64_t w[10];
	bool b = c;
	memcpy(w, x, sizeof x);

// After i words have been computed, the oldest word, which the next one will
// replace, is that of index i modulo 10
#define W(i) w[(i) % 10]

	// Three words at a time. The loop is unrolled completely (which
	// -fno-unroll-loops would otherwise prevent), so that the indices are
	// constants, and the words are kept in registers
#pragma GCC unroll 128
	for (int i = 0; i < WORDS; i += 3) {
		const uint64_t a0 = SHIFT(W(i + 6), W(i + 7)), a1 = SHIFT(W(i + 7), W(i + 8)), a2 = SHIFT(W(i + 8), W(i + 9));
		W(i) = sbb(a0, W(i + 1), &b);
		if (i + 1 < WORDS) W(i + 1) = sbb(a1, W(i + 2), &b);
		if (i + 2 < WORDS) W(i + 2) = sbb(a2, W(i + 3), &b);
	}

	// The outputs of the block start 3 * P % 8 bytes after the previous ones,
	// modulo eight, and one more word is necessary when they pass a word
	int start = out - (const char *)x + 3 * P % 8;
	if (start > 8) {
		start -= 8;
		W(WORDS) = sbb(SHIFT(W(WORDS + 6), W(WORDS + 7)), W(WORDS + 1), &b);
#pragma GCC unroll 10
		for (int j = 0; j < 10; j++) x[j] = W(WORDS + 1 + j);
	}
	else {
#pragma GCC unroll 10
		for (int j = 0; j < 10; j++) x[j] = W(WORDS + j);
	}
	c = b;
	out = (const char *)x + start;
}

static inline uint64_t next(void) {
	if (pos == 9) {
		refill();
		pos = 0;
	}
	uint64_t result;
	memcpy(&result, out + 8 * pos++, sizeof result);
	return result;
}

/* James's initialization: the elements are the lowest 24 bits of the outputs
   of the MCG with multiplier 40014 and modulus 2147483563, the most recent
   element first, and the first 24 outputs follow them. */
static void init(int64_t seed) {
	int32_t u[48];
	for (int k = 24; k-- != 0;) u[k] = (seed = 40014 * seed % 2147483563) & 0xffffff;
	// The first 24 outputs, an element at a time
	for (int k = 24; k < 48; k++) {
		const int32_t t = u[k - 10] - u[k - 24] - c;
		c = t < 0;
		u[k] = t & 0xffffff;
	}
	// The last 80 of the 144 bytes of the 48 elements: the outputs are the last 72
	for (int k = 64; k < 144; k++) ((unsigned char *)x)[k - 64] = u[k / 3] >> 8 * (k % 3);
}

#define INIT init(314159265);

#include "harness.c"
