/*
 * Marker parsing, canonical Huffman tables and entropy decoding for jpg_0XC3.cpp
 *
 * The scan is unstuffed once (openScan), so the sample loop refills a 64-bit buffer without testing for markers.
 * A sample is a Huffman code (its value is the number of difference bits) and those bits: one table lookup gives both lengths.
 */

#ifndef HUFFMAN_BITREADER_H
#define HUFFMAN_BITREADER_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Public error codes */
#define HB_OK 0
#define HB_ERR_EOF -1
#define HB_ERR_MARKER -2
#define HB_ERR_BADARG -3
#define HB_ERR_NOMEM -4
#define HB_ERR_FORMAT -5

// Prefix lengths of the lookup tables. At most 13: two entries (13 + 15 bits each) must fit in one 56-bit refill. The multi tables need at least kLookupBits.
#ifndef kLookupBits
#define kLookupBits 10
#endif
#ifndef kMultiBits
#define kMultiBits 12
#endif
#ifndef kSmallMultiBits
#define kSmallMultiBits 10
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Simple DataStream helpers (used by convenience DHT parser if desired) */
typedef struct {
	const uint8_t *buf;
	size_t len;
	size_t idx;
} DataStream;

/* Frame / Scan headers (minimal) */
typedef struct {
	int acTabSel;
	int dcTabSel;
	int scanCompSel;
} ScanComponent;

/* Huffman table (canonical representation) */
typedef struct {
	uint16_t min_code[17];
	uint16_t max_code[17];
	int val_ptr[17];
	uint8_t *vals;
	int num_vals;
} HuffTable;

typedef struct {
	int id; // Ci: any 0..255 (T.81 B.2.2), matched by scan Cs
	int hSamp;
	int quantTableSel;
	int vSamp;
} ComponentSpec;

typedef struct {
	int xDim, yDim, numComp, precision;
	// components array (index 1..numComp) allocated when needed
	ComponentSpec *components;
} FrameHeader;

typedef struct {
	int numComp;
	int selection, spectralEnd, ah, al;
	ScanComponent *components; // allocated length numComp
} ScanHeader;

/* Minimal decoder state */
typedef struct {
	DataStream ds;
	FrameHeader frame;
	ScanHeader scan;
	HuffTable huffTables[4][2]; // t (0..3) x class (0=DC,1=AC)

	int xDim, yDim;
	int precision;
	int numComp;
	int selection;
} Decoder;

static inline int hb_huff_build_from_dht_block(HuffTable *h, const uint8_t *dht_bits16, const uint8_t *dht_vals, int num_vals);
static inline void hb_huff_free(HuffTable *h);

#ifdef __cplusplus
}
#endif

/* Implementation */
#ifdef __cplusplus
extern "C" {
#endif

/* Small DataStream helpers used by the DHT convenience parser */
static inline uint16_t ds_get16(DataStream *s) {
	if (s->idx + 2 > s->len)
		return 0;
	uint16_t v = (s->buf[s->idx] << 8) | s->buf[s->idx + 1];
	s->idx += 2;
	return v;
}
static inline uint8_t ds_get8(DataStream *s) {
	if (s->idx + 1 > s->len)
		return 0;
	return s->buf[s->idx++];
}

/* ---- Huffman table build & decode (canonical) ---- */

/* Read DHT and build HuffTable[t][class] via hb_huff_build_from_dht_block.
   Keeps the same t/c mapping as earlier code: low nibble = table id (t), high nibble = class (c). */
static inline int read_DHT_and_build(DataStream *ds, HuffTable out[4][2]) {
	uint16_t len = ds_get16(ds);
	if (len < 2 || (size_t)(len - 2) > ds->len - ds->idx)
		return -1; // reads past the end return 0, so a bad length would loop (forever for 0 or 1)
	size_t start = ds->idx;
	while ((ds->idx - start) < (len - 2)) {
		int temp = ds_get8(ds);
		int t = temp & 0x0F;
		int c = (temp >> 4) & 0x0F;
		// T.81 B.2.4.2: table destination Th is 0..3 and table class Tc is 0..1.
		// out[] is HuffTable[4][2]; an out-of-range Th/Tc from a crafted DHT would
		// index past it and corrupt memory (hb_huff_build_from_dht writes there).
		if (t >= 4 || c >= 2)
			return -1;
		uint8_t counts16[16];
		int total = 0;
		for (int i = 0; i < 16; ++i) {
			counts16[i] = ds_get8(ds);
			total += counts16[i];
		}
		uint8_t *vals = NULL;
		if (total > 0) {
			vals = (uint8_t *)malloc((size_t)total);
			if (!vals)
				return -1;
			int p = 0;
			for (int i = 0; i < 16; ++i)
				for (int j = 0; j < counts16[i]; ++j)
					vals[p++] = ds_get8(ds);
		}
		hb_huff_free(&out[t][c]); // a later DHT may redefine a table
		// hb_huff_build_from_dht_block expects a 16-byte counts array and vals
		int rc = hb_huff_build_from_dht_block(&out[t][c], counts16, vals, total);
		if (vals) {
			free(vals);
			vals = NULL;
		}
		if (rc != HB_OK)
			return -1;
	}
	return 0;
}

/* hb_huff_build_from_dht: build canonical table from bits[1..16] and vals[] */
static inline int hb_huff_build_from_dht(HuffTable *h, const uint8_t bits[17], const uint8_t *vals, int num_vals) {
	if (!h || !bits || (num_vals > 0 && !vals))
		return HB_ERR_BADARG;
	memset(h, 0, sizeof(*h));
	int total = 0;
	for (int L = 1; L <= 16; ++L)
		total += bits[L];
	if (total != num_vals)
		return HB_ERR_FORMAT;
	if (num_vals > 0) {
		h->vals = (uint8_t *)malloc((size_t)num_vals);
		if (!h->vals)
			return HB_ERR_NOMEM;
		memcpy(h->vals, vals, (size_t)num_vals);
	} else {
		h->vals = NULL;
	}
	h->num_vals = num_vals;
	int idx = 0;
	for (int L = 1; L <= 16; ++L) {
		h->val_ptr[L] = idx;
		idx += bits[L];
	}
	uint32_t code = 0;
	for (int L = 1; L <= 16; ++L) {
		code <<= 1;
		if (bits[L] == 0) {
			h->min_code[L] = 0xFFFF;
			h->max_code[L] = 0xFFFF;
		} else {
			h->min_code[L] = (uint16_t)code;
			h->max_code[L] = (uint16_t)(code + bits[L] - 1);
			code += bits[L];
		}
	}
	if (code > (1u << 16)) {
		hb_huff_free(h);
		return HB_ERR_FORMAT;
	}
	return HB_OK;
}

/* Convenience: build from DHT block of 16 counts + vals */
static inline int hb_huff_build_from_dht_block(HuffTable *h, const uint8_t *dht_bits16, const uint8_t *dht_vals, int num_vals) {
	if (!dht_bits16)
		return HB_ERR_BADARG;
	uint8_t bits[17];
	bits[0] = 0;
	for (int i = 0; i < 16; ++i)
		bits[i + 1] = dht_bits16[i];
	return hb_huff_build_from_dht(h, bits, dht_vals, num_vals);
}

/* Free HuffTable resources */
static inline void hb_huff_free(HuffTable *h) {
	if (!h)
		return;
	if (h->vals) {
		free(h->vals);
		h->vals = NULL;
	}
	memset(h, 0, sizeof(*h));
}

/* Utility: free allocated frame/scan arrays + HuffTables */
static void decoder_free(Decoder *d) {
	if (!d)
		return;
	if (d->frame.components) {
		free(d->frame.components);
		d->frame.components = NULL;
	}
	if (d->scan.components) {
		free(d->scan.components);
		d->scan.components = NULL;
	}
	for (int t = 0; t < 4; ++t)
		for (int c = 0; c < 2; ++c)
			hb_huff_free(&d->huffTables[t][c]);
}

/* Read frame (SOF) - simplified: allocate components array sized by numComp */
static int read_frame_header(DataStream *ds, FrameHeader *f) {
	uint16_t len = ds_get16(ds);
	(void)len;
	if (ds->idx >= ds->len)
		return -1;
	f->precision = ds_get8(ds);
	f->yDim = ds_get16(ds);
	f->xDim = ds_get16(ds);
	f->numComp = ds_get8(ds);
	f->components = (ComponentSpec *)calloc(f->numComp + 1, sizeof(ComponentSpec));
	if (!f->components)
		return -1;
	for (int i = 1; i <= f->numComp; ++i) {
		f->components[i].id = ds_get8(ds); // store by position: Ci is a label, not an index (issue 1054)
		int tmp = ds_get8(ds);
		f->components[i].hSamp = (tmp >> 4) & 0xF;
		f->components[i].vSamp = tmp & 0xF;
		f->components[i].quantTableSel = ds_get8(ds);
	}
	return 0;
}

/* Read scan (SOS) - simplified */
static int read_scan_header(DataStream *ds, ScanHeader *s) {
	uint16_t len = ds_get16(ds);
	(void)len;
	if (ds->idx >= ds->len)
		return -1;
	s->numComp = ds_get8(ds);
	// T.81 B.2.3: Ns is 1..4. Reject 0 (calloc(0) followed by scan.components[0]
	// accesses is a heap overflow) and absurd component counts.
	if (s->numComp < 1 || s->numComp > 4)
		return -1;
	s->components = (ScanComponent *)calloc(s->numComp, sizeof(ScanComponent));
	if (!s->components)
		return -1;
	for (int i = 0; i < s->numComp; ++i) {
		s->components[i].scanCompSel = ds_get8(ds);
		int tmp = ds_get8(ds);
		s->components[i].dcTabSel = (tmp >> 4) & 0xF;
		s->components[i].acTabSel = tmp & 0xF;
		// Lossless scans use only the DC table. Ignore the unused AC selector.
		if (s->components[i].dcTabSel >= 4)
			return -1;
	}
	s->selection = ds_get8(ds);
	s->spectralEnd = ds_get8(ds);
	int tmp = ds_get8(ds);
	s->ah = (tmp >> 4) & 0xF;
	s->al = tmp & 0xF;
	return 0;
}

/* Skip APPn/COM */
static int skip_segment(DataStream *ds) {
	uint16_t len = ds_get16(ds);
	if (len < 2)
		return -1;
	ds->idx += (len - 2);
	if (ds->idx > ds->len)
		return -1;
	return 0;
}

// Entropy-coded data with the stuffed zeros removed, then zero padding.
typedef struct {
	uint8_t *bytes;
	size_t numBits;
	bool isMarker;  // the data stop at a marker, not at the end of the file
	bool heapAlloc; // true if bytes was malloc'd (false when using caller's stack buffer)
} ScanBits;

static bool openScan(ScanBits *s, const uint8_t *buf, size_t len, size_t start, size_t padding, uint8_t *stackBuf, size_t stackCap) {
	const uint8_t *src = buf + (start < len ? start : len), *end = buf + len;
	s->isMarker = false;
	s->heapAlloc = false;
	// Fast single-pass path into caller's stack buffer for small frames (handles multi-frame files too).
	if (stackCap > padding) {
		size_t cap = stackCap - padding;
		const uint8_t *p = src;
		uint8_t *dst = stackBuf;
		size_t written = 0;
		bool overflow = false;
		while (p < end) {
			size_t rem = (size_t)(end - p);
			size_t room = cap - written;
			size_t chunk = (rem < room) ? rem : room;
			const uint8_t *ff = (const uint8_t *)memchr(p, 0xFF, chunk);
			if (ff == NULL) {
				if (rem > room) {
					overflow = true;
					break;
				}
				memcpy(dst, p, rem);
				dst += rem;
				break;
			}
			size_t n = (size_t)(ff - p);
			if (ff + 1 >= end) {
				memcpy(dst, p, n);
				dst += n;
				break;
			}
			if (ff[1] != 0) {
				memcpy(dst, p, n);
				dst += n;
				s->isMarker = true;
				break;
			}
			if (written + n + 1 > cap) {
				overflow = true;
				break;
			}
			memcpy(dst, p, n + 1);
			dst += n + 1;
			written += n + 1;
			p = ff + 2;
		}
		if (!overflow) {
			memset(dst, 0, padding);
			s->bytes = stackBuf;
			s->numBits = (size_t)(dst - stackBuf) * 8;
			return true;
		}
	}
	const uint8_t *stop = src;
	s->isMarker = false;
	while ((stop = (const uint8_t *)memchr(stop, 0xFF, (size_t)(end - stop))) != NULL) {
		if (stop + 1 >= end)
			break;
		if (stop[1] != 0) {
			s->isMarker = true;
			break;
		}
		stop += 2;
	}
	if (stop == NULL)
		stop = end;
	uint8_t *dst = s->bytes = (uint8_t *)malloc((size_t)(stop - src) + padding);
	if (dst == NULL)
		return false;
	s->heapAlloc = true;
	while (src < stop) {
		const uint8_t *ff = (const uint8_t *)memchr(src, 0xFF, (size_t)(stop - src));
		size_t n = (ff == NULL) ? (size_t)(stop - src) : (size_t)(ff + 1 - src);
		memcpy(dst, src, n);
		dst += n;
		src += n + (ff != NULL);
	}
	memset(dst, 0, padding);
	s->numBits = (size_t)(dst - s->bytes) * 8;
	return true;
}

static inline uint64_t be64(const uint8_t *p) {
	return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) | ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32) |
		   ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) | ((uint64_t)p[6] << 8) | p[7];
}

typedef struct {
	const uint8_t *next;
	uint64_t buf; // next bit is the top bit
	int bits;	  // valid bits in buf
} BitReader;

static inline void refill(BitReader *b) { // to at least 56 bits
	b->buf |= be64(b->next) >> b->bits;
	b->next += (63 - b->bits) >> 3;
	b->bits |= 56;
}

static inline void consume(BitReader *b, int n) {
	b->buf <<= n;
	b->bits -= n;
}

// Difference of n bits at the top of v (T.81 F.2.2.1 EXTEND): a leading 0 marks a negative value. n is 0..15
static inline int extendBits(uint64_t v, int n) {
	int64_t m = ~((int64_t)v >> 63); // -1 if negative
	return (int)(((((v ^ m) >> 1) >> (63 - n)) ^ m) - m);
}

// Lookup entry for each kLookupBits prefix: code length + difference bits, code length << 8, difference bits << 16; 0 if the code is longer, unknown or special.
static void buildLookup(const HuffTable *h, uint32_t lookup[1 << kLookupBits]) {
	memset(lookup, 0, sizeof(uint32_t) << kLookupBits);
	for (int L = 1; (L <= kLookupBits) && (h->num_vals > 0); ++L) {
		if (h->min_code[L] == 0xFFFF)
			continue;
		for (int code = h->min_code[L]; code <= h->max_code[L] && code < (1 << L); ++code) {
			uint32_t n = h->vals[h->val_ptr[L] + code - h->min_code[L]];
			if (n > 15)
				continue;
			uint32_t *e = lookup + (code << (kLookupBits - L));
			for (int i = 0; i < (1 << (kLookupBits - L)); ++i)
				e[i] = (L + n) | (L << 8) | (n << 16);
		}
	}
}

// 2-sample pre-decoded entry for each K-bit prefix (K <= 13): fits in uint32_t (16 KB for K=12).
// Used for predictors 2..7 and high-entropy predictor 1. 0 = slow path.
// Bits 0..4: totalBits (0..28), 5: isPair (0 or 1), 6..9: tailShift, 10..13: tailBits, 20..31: signed 12-bit d0.
static inline int pair2TotalBits(uint32_t e) { return (int)(e & 0x1F); }
static inline int pair2IsPair(uint32_t e) { return (int)((e >> 5) & 1); }
static inline int pair2TailShift(uint32_t e) { return (int)((e >> 6) & 0xF); }
static inline int pair2TailBits(uint32_t e) { return (int)((e >> 10) & 0xF); }
static inline int pair2D0(uint32_t e) { return (int)((int32_t)e >> 20); }

// 4-sample pre-decoded entry for each K-bit prefix (K <= 13): fits in uint64_t (32 KB for K=12).
// Used for low/medium-entropy predictor 1. 0 = slow path.
// Bits 0..4: totalBits (0..28), 5..6: count-1 (0..3), 7..10: tailShift, 11..14: tailBits,
// 28..39 / 40..51 / 52..63: signed 12-bit prefix sums p0, p1, p2 (replicated into unused slots).
static inline int multiTotalBits(uint64_t e) { return (int)(e & 0x1F); }
static inline int multiCountM1(uint64_t e) { return (int)((e >> 5) & 3); }
static inline int multiTailShift(uint64_t e) { return (int)((e >> 7) & 0xF); }
static inline int multiTailBits(uint64_t e) { return (int)((e >> 11) & 0xF); }
static inline int multiP0(uint64_t e) { return (int)((int64_t)(e << 24) >> 52); }
static inline int multiP1(uint64_t e) { return (int)((int64_t)(e << 12) >> 52); }
static inline int multiP2(uint64_t e) { return (int)((int64_t)e >> 52); }

// Any sample, with `avail` bits left in the scan. Returns the bits used, HB_ERR_EOF if there are too few, HB_ERR_FORMAT if invalid.
static int decodeSampleSlow(const HuffTable *h, uint64_t v, size_t avail, int *diff) {
	if (h->num_vals == 0) // never defined
		return HB_ERR_FORMAT;
	for (int L = 1; L <= 16; ++L) {
		if ((size_t)L > avail)
			return HB_ERR_EOF;
		int code = (int)(v >> (64 - L));
		if ((h->min_code[L] == 0xFFFF) || (code < h->min_code[L]) || (code > h->max_code[L]))
			continue;
		int n = h->vals[h->val_ptr[L] + code - h->min_code[L]];
		if (n > 16)
			return HB_ERR_FORMAT;
		if (n == 16) { // T.81 H.1.2.2: no bits follow
			*diff = 32768;
			return L;
		}
		if ((size_t)(L + n) > avail)
			return HB_ERR_EOF;
		*diff = extendBits(v << L, n);
		return L + n;
	}
	return HB_ERR_FORMAT;
}

/* helper: find scan component index that matches frame component id Ci, or -1 */
static inline int find_scan_comp_idx_for_component(Decoder *d, int comp_id) {
	for (int s = 0; s < d->scan.numComp; ++s) {
		if (d->scan.components[s].scanCompSel == comp_id)
			return s;
	}
	return -1;
}

static inline int is_sof(uint16_t marker) {
	if (marker < 0xFFC0 || marker > 0xFFCF)
		return 0;
	if (marker == 0xFFC4)
		return 0; /* DHT */
	if (marker == 0xFFCC)
		return 0; /* DAC (treat unsupported) */
	return 1;
}

#ifdef __cplusplus
}

template <int K>
static void buildPair2(const uint32_t lookup[1 << kLookupBits], uint32_t pairs[1 << K]) {
	const uint32_t sz = 1u << K;
	const uint32_t mask = sz - 1;
	const int shiftToLut = K - kLookupBits;
	for (uint32_t i = 0; i < sz; ++i) {
		uint32_t f = lookup[i >> shiftToLut];
		if (f == 0) {
			pairs[i] = 0;
			continue;
		}
		int tot = (int)(f & 0xFF);
		int L = (int)((f >> 8) & 0xFF);
		int n = (int)(f >> 16);
		if (tot < K) {
			uint32_t f2 = lookup[((i << tot) & mask) >> shiftToLut];
			int L2 = (int)((f2 >> 8) & 0xFF);
			if ((f2 != 0) && (tot + L2 <= K)) {
				int d0 = extendBits((uint64_t)i << (64 - K + L), n);
				int tot2 = (int)(f2 & 0xFF);
				int n2 = (int)(f2 >> 16);
				pairs[i] = (uint32_t)(tot + tot2) | (1u << 5) | ((uint32_t)(tot + L2) << 6) | ((uint32_t)n2 << 10) | ((uint32_t)(d0 & 0xFFF) << 20);
				continue;
			}
		}
		pairs[i] = (uint32_t)tot | ((uint32_t)L << 6) | ((uint32_t)n << 10);
	}
}

template <int K>
static void buildMulti(const uint32_t lookup[1 << kLookupBits], uint64_t multi[1 << K]) {
	const uint32_t sz = 1u << K;
	const uint32_t mask = sz - 1;
	const int shiftToLut = K - kLookupBits;
	for (uint32_t i = 0; i < sz; ++i) {
		uint32_t f = lookup[i >> shiftToLut];
		if (f == 0) {
			multi[i] = 0;
			continue;
		}
		int pos = 0, cnt = 0;
		int d[3] = {0, 0, 0};
		int tailShift = 0, tailN = 0;
		for (;;) {
			int tot = (int)(f & 0xFF);
			int L = (int)((f >> 8) & 0xFF);
			int n = (int)(f >> 16);
			if ((cnt < 3) && (pos + tot < K)) {
				int nextPos = pos + tot;
				uint32_t fnext = lookup[((i << nextPos) & mask) >> shiftToLut];
				int Lnext = (int)((fnext >> 8) & 0xFF);
				if ((fnext != 0) && (nextPos + Lnext <= K)) {
					int dv = extendBits((uint64_t)i << (64 - K + pos + L), n);
					d[cnt] = (cnt > 0) ? (d[cnt - 1] + dv) : dv;
					pos = nextPos;
					cnt++;
					f = fnext;
					continue;
				}
			}
			tailShift = pos + L;
			tailN = n;
			pos += tot;
			int last = (cnt > 0) ? d[cnt - 1] : 0;
			for (int k = cnt; k < 3; ++k)
				d[k] = last;
			cnt++;
			break;
		}
		multi[i] = (uint64_t)pos | ((uint64_t)(cnt - 1) << 5) | ((uint64_t)tailShift << 7) | ((uint64_t)tailN << 11) |
				   (((uint64_t)(d[0] & 0xFFF)) << 28) | (((uint64_t)(d[1] & 0xFFF)) << 40) | (((uint64_t)(d[2] & 0xFFF)) << 52);
	}
}
#endif

#endif /* HUFFMAN_BITREADER_H */
