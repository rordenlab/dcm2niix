// jpg_0XC3.cpp
// Only handles images encoded with Start Of Frame marker 0xFFC3
// aka "SOF3" Lossless (sequential)
// more common lossy jpeg requires a different library
// supports 8-bit, 16-bit and RGB (24-bit)
// see Annex H of ISO/IEC 10918-1 : 1993(E)
// Uses helpers in jpg_0XC3_helper.h.

#include "jpg_0XC3.h"
#include "jpg_0XC3_helper.h"
#include "print.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RETURN_PLANAR_DEFAULT 1
#define kMinLargeMultiPixels 8192 // smaller frames use 10-bit tables
#define kCacheSlots 2             // 37 KB each, per thread

enum { kModeSingle = 0, kModePair10 = 1, kModePair12 = 2, kModeMulti10 = 3, kModeMulti12 = 4 };

typedef struct {
	const HuffTable *huff[3];
	const uint32_t *lookup[3];
	const uint32_t *pair2; // 12-bit or 10-bit 2-sample table (uint32_t)
	const uint64_t *multi; // 12-bit or 10-bit 4-sample table (uint64_t, predictor 1)
	uint16_t *plane[3];
	size_t width, height;
	int start; // prediction of the first sample
	int mode;
} Planes;

typedef struct {
	uint16_t min_code[17], max_code[17];
	uint8_t vals[32];
	int num_vals; // 0 if not reusable
	int mode;
	uint32_t lookup[1 << kLookupBits];
	union {
		uint32_t pair2[1 << kMultiBits];
		uint64_t multi[1 << kMultiBits];
	};
} TableCacheEntry;

// Tables of h for mode. Consecutive frames often repeat a DHT. The slots outlive the frame: whatever changes the tables must be compared here.
static const TableCacheEntry *getTables(const HuffTable *h, int mode) {
	static thread_local TableCacheEntry slots[kCacheSlots];
	static thread_local int next = 0;
	const bool isReusable = (h->num_vals > 0) && (h->num_vals <= 32);
	for (int i = 0; isReusable && (i < kCacheSlots); ++i) {
		const TableCacheEntry *c = &slots[i];
		if ((c->num_vals == h->num_vals) && (c->mode == mode) &&
			(memcmp(c->min_code, h->min_code, sizeof(h->min_code)) == 0) &&
			(memcmp(c->max_code, h->max_code, sizeof(h->max_code)) == 0) &&
			(memcmp(c->vals, h->vals, (size_t)h->num_vals) == 0))
			return c;
	}
	TableCacheEntry *c = &slots[next];
	next = (next + 1) % kCacheSlots;
	c->num_vals = isReusable ? h->num_vals : 0;
	c->mode = mode;
	memcpy(c->min_code, h->min_code, sizeof(h->min_code));
	memcpy(c->max_code, h->max_code, sizeof(h->max_code));
	if (isReusable) // vals is NULL for an undefined table
		memcpy(c->vals, h->vals, (size_t)h->num_vals);
	buildLookup(h, c->lookup);
	if (mode == kModeMulti12)
		buildMulti<kMultiBits>(c->lookup, c->multi);
	else if (mode == kModeMulti10)
		buildMulti<kSmallMultiBits>(c->lookup, c->multi);
	else if (mode == kModePair12)
		buildPair2<kMultiBits>(c->lookup, c->pair2);
	else if (mode == kModePair10)
		buildPair2<kSmallMultiBits>(c->lookup, c->pair2);
	return c;
}

// Predictions from the left, above and above left samples. Samples are unsigned (T.81 H.1): predictors 5-7 halve, so the sign matters.
template <int kPredictor>
static inline int predict(int a, int b, int c) {
	switch (kPredictor) {
	case 2:
		return b;
	case 3:
		return c;
	case 4:
		return a + b - c;
	case 5:
		return a + ((b - c) >> 1);
	case 6:
		return b + ((a - c) >> 1);
	case 7:
		return (a + b) >> 1;
	default:
		return a;
	}
}

template <int kPredictor>
static inline int predictAt(int a, const uint16_t *up, size_t x) {
	return (kPredictor == 1) ? a : predict<kPredictor>(a, up[x], up[x - 1]);
}

// One sample; needs 25 valid bits. Returns the reader, with next NULL if the code is invalid.
// By value: a pointer keeps the caller's reader in memory unless this is inlined (30% slower).
static inline BitReader decodeSample(const Planes *s, int p, BitReader b, int *diff) {
	uint32_t e = s->lookup[p][b.buf >> (64 - kLookupBits)];
	if (e != 0) {
		*diff = extendBits(b.buf << (e >> 8 & 0xFF), e >> 16);
		consume(&b, e & 0xFF);
		return b;
	}
	refill(&b);
	int n = decodeSampleSlow(s->huff[p], b.buf, 64, diff);
	if (n < 0)
		b.next = NULL;
	else
		consume(&b, n);
	return b;
}

// Decode one row of a single plane with predictor 1, up to 4 samples per lookup.
template <int K>
static bool decodeRowMultiP1(const Planes *s, size_t y, BitReader *reader) {
	BitReader b = *reader;
	uint16_t *out = s->plane[0] + y * s->width;
	const uint64_t *multi = s->multi;
	const size_t width = s->width;
	int a = (y > 0) ? *(out - width) : s->start;
	int diff;
	size_t x = 0;
	while (x + 8 <= width) {
		refill(&b);
		for (int i = 0; i < 2; ++i) {
			uint64_t e = multi[b.buf >> (64 - K)];
			if (e == 0) {
				b = decodeSample(s, 0, b, &diff);
				if (b.next == NULL)
					return false;
				a = out[x++] = (uint16_t)(a + diff);
				break;
			}
			int tail = extendBits(b.buf << multiTailShift(e), multiTailBits(e));
			consume(&b, multiTotalBits(e));
			out[x] = (uint16_t)(a + multiP0(e));
			out[x + 1] = (uint16_t)(a + multiP1(e));
			out[x + 2] = (uint16_t)(a + multiP2(e));
			a = (uint16_t)(a + multiP2(e) + tail);
			x += multiCountM1(e);
			out[x++] = (uint16_t)a;
		}
	}
	for (; x < width; ++x) {
		refill(&b);
		b = decodeSample(s, 0, b, &diff);
		if (b.next == NULL)
			return false;
		a = out[x] = (uint16_t)(a + diff);
	}
	*reader = b;
	return true;
}

// Decode one row of a single plane, up to 2 samples per lookup.
template <int K, int kPredictor>
static bool decodeRowPair2(const Planes *s, size_t y, BitReader *reader) {
	BitReader b = *reader;
	uint16_t *out = s->plane[0] + y * s->width;
	const uint16_t *up = (y > 0) ? (out - s->width) : NULL; // not read by predictor 1
	const uint32_t *pair2 = s->pair2;
	const size_t width = s->width;
	int diff;
	refill(&b);
	b = decodeSample(s, 0, b, &diff);
	if (b.next == NULL)
		return false;
	int a = out[0] = (uint16_t)(((y > 0) ? up[0] : s->start) + diff);
	size_t x = 1;
	while (x + 4 <= width) {
		refill(&b);
		for (int i = 0; i < 2; ++i) {
			uint32_t e = pair2[b.buf >> (64 - K)];
			if (e == 0) {
				b = decodeSample(s, 0, b, &diff);
				if (b.next == NULL)
					return false;
				a = out[x] = (uint16_t)(predictAt<kPredictor>(a, up, x) + diff);
				++x;
				break;
			}
			int tail = extendBits(b.buf << pair2TailShift(e), pair2TailBits(e));
			consume(&b, pair2TotalBits(e));
			int a0 = out[x] = (uint16_t)(predictAt<kPredictor>(a, up, x) + pair2D0(e));
			if (kPredictor == 1) // d0 is 0 if not a pair
				a = (uint16_t)(a0 + tail);
			else {
				int a1 = predictAt<kPredictor>(a0, up, x + 1);
				a = (uint16_t)((pair2IsPair(e) ? a1 : a0) + tail);
			}
			x += pair2IsPair(e);
			out[x++] = (uint16_t)a;
		}
	}
	for (; x < width; ++x) {
		refill(&b);
		b = decodeSample(s, 0, b, &diff);
		if (b.next == NULL)
			return false;
		a = out[x] = (uint16_t)(predictAt<kPredictor>(a, up, x) + diff);
	}
	*reader = b;
	return true;
}

// Decode one row of kComps interleaved planes (interleaved RGB, and the exact checked retry of any row).
template <int kPredictor, int kComps, bool kIsChecked>
static int decodeRow(const Planes *s, size_t y, BitReader *reader, const ScanBits *scan, size_t *numDecoded) {
	BitReader b = *reader;
	uint16_t *row[kComps];
	int left[kComps], aboveLeft[kComps];
	for (int p = 0; p < kComps; ++p) {
		row[p] = s->plane[p] + y * s->width;
		left[p] = aboveLeft[p] = (y > 0) ? *(row[p] - s->width) : s->start; // first sample: predicted from above
	}
	bool isRefill = false;
	for (size_t x = 0; x < s->width; ++x) {
		for (int p = 0; p < kComps; ++p) {
			int pred = left[p];
			if (kPredictor != 1) {
				int above = *(row[p] + x - s->width);
				pred = (x > 0) ? predict<kPredictor>(left[p], above, aboveLeft[p]) : above;
				aboveLeft[p] = above;
			}
			isRefill = !isRefill;
			if (isRefill) // enough for two table lookups
				refill(&b);
			uint32_t e = kIsChecked ? 0 : s->lookup[p][b.buf >> (64 - kLookupBits)];
			int diff;
			if (e != 0) {
				diff = extendBits(b.buf << (e >> 8 & 0xFF), e >> 16);
				consume(&b, e & 0xFF);
			} else {
				refill(&b);
				size_t used = (b.next - scan->bytes) * 8 - b.bits;
				int n = decodeSampleSlow(s->huff[p], b.buf, !kIsChecked ? 64 : used < scan->numBits ? scan->numBits - used : 0, &diff);
				if (n < 0) {
					*numDecoded = x * kComps + p;
					return n;
				}
				consume(&b, n);
				refill(&b);
			}
			left[p] = (uint16_t)(pred + diff);
			row[p][x] = left[p];
		}
	}
	*reader = b;
	*numDecoded = s->width * kComps;
	return HB_OK;
}

// False if a code is invalid; the caller checks for reading past the end of the scan.
template <int kPredictor, int kComps>
static bool decodeRowFast(const Planes *s, size_t y, BitReader *b, const ScanBits *scan) {
	switch ((kComps == 1) ? s->mode : -1) {
	case kModeMulti12:
		return decodeRowMultiP1<kMultiBits>(s, y, b);
	case kModeMulti10:
		return decodeRowMultiP1<kSmallMultiBits>(s, y, b);
	case kModePair12:
		return decodeRowPair2<kMultiBits, kPredictor>(s, y, b);
	case kModePair10:
		return decodeRowPair2<kSmallMultiBits, kPredictor>(s, y, b);
	default:
		size_t n;
		return decodeRow<kPredictor, kComps, false>(s, y, b, scan, &n) == HB_OK;
	}
}

template <int kPredictor, int kComps>
static int decodePlanes(const Planes *s, BitReader *reader, const ScanBits *scan, size_t *numDecoded) {
	for (size_t y = 0; y < s->height; ++y) {
		// the first row has no row above: every predictor becomes 1
		BitReader b = *reader;
		size_t n = s->width * kComps;
		bool isOK = (y > 0) ? decodeRowFast<kPredictor, kComps>(s, y, &b, scan) : decodeRowFast<1, kComps>(s, y, &b, scan);
		int r = HB_OK;
		if (!isOK || ((size_t)(b.next - scan->bytes) * 8 - b.bits > scan->numBits)) { // repeat to find where it fails
			b = *reader;
			n = 0;
			r = (y > 0) ? decodeRow<kPredictor, kComps, true>(s, y, &b, scan, &n) : decodeRow<1, kComps, true>(s, y, &b, scan, &n);
		}
		*numDecoded += n;
		if (r != HB_OK)
			return r;
		*reader = b;
	}
	return HB_OK;
}

template <int kComps>
static int decodePlanes(int predictor, const Planes *s, BitReader *reader, const ScanBits *scan, size_t *numDecoded) {
	switch (predictor) {
	case 2:
		return decodePlanes<2, kComps>(s, reader, scan, numDecoded);
	case 3:
		return decodePlanes<3, kComps>(s, reader, scan, numDecoded);
	case 4:
		return decodePlanes<4, kComps>(s, reader, scan, numDecoded);
	case 5:
		return decodePlanes<5, kComps>(s, reader, scan, numDecoded);
	case 6:
		return decodePlanes<6, kComps>(s, reader, scan, numDecoded);
	case 7:
		return decodePlanes<7, kComps>(s, reader, scan, numDecoded);
	default:
		return decodePlanes<1, kComps>(s, reader, scan, numDecoded);
	}
}

// Core decoder operating on an already-loaded byte buffer. Caller owns `buf` and frees it on return.
// Issue 1017: the buffer-based core lets multi-fragment encapsulated pixel data be reassembled in RAM (see dicom_fragments.cpp + decode_JPEG_SOF_0XC3_mem below) without round-tripping through a temp file.
static unsigned char *decode_JPEG_SOF_0XC3_core(uint8_t *buf, size_t flen, int skipBytes, bool verbose,
												int *xDim, int *yDim, int *bits, int *frames, int diskBytes, bool isStrict) {

	/* Pre-declare and initialize to satisfy goto/fail uses */
	const char *err = NULL;
	char errbuf[64];
	unsigned char *out = NULL;
	uint16_t *all_output = NULL;
	int bytes_per_sample = 0;
	size_t bytes_per_pixel = 0;
	size_t out_len = 0;
	size_t npix = 0;
	size_t total_samples = 0;
	int numPasses = 1, compsPerPass = 1;
	size_t numDecoded = 0;
	Planes planes;
	BitReader reader;
	ScanBits scan;
	uint32_t stackLookups[3][1 << kLookupBits];
	uint16_t marker = 0;
	bool do_interleaved = false;
	int lnHufTables = 0;
	Decoder d;
	memset(&d, 0, sizeof(d));
	memset(&scan, 0, sizeof(scan));
	memset(&planes, 0, sizeof(planes));

	if (buf == NULL)
		return NULL;

	d.ds.buf = buf;
	d.ds.len = flen;
	d.ds.idx = (size_t)skipBytes;
	d.precision = 16;
	d.numComp = 0;

	/* parse markers until SOF */
	marker = ds_get16(&d.ds);
	if (marker != 0xFFD8) {
		err = "missing JPEG signature (0xFFD8)";
		goto done;
	}
	marker = ds_get16(&d.ds);

	// Parse pre-SOF segments (DHT, DQT, APPn, COM, etc.) until a real SOF marker is reached
	while (!is_sof(marker)) {

		if (marker == 0xFFC4) {
			if (read_DHT_and_build(&d.ds, d.huffTables) < 0) {
				err = "Unable to read DHT 0xFFC4";
				goto done;
			}
		} else if (marker == 0xFFDB) {
			if (skip_segment(&d.ds) < 0) {
				err = "Unable to skip DQT (0xFFDB)";
				goto done;
			}
		} else if (marker == 0xFFCC) {
			err = "Unsupported tag 0xFFCC";
			goto done;
		} else if ((marker >= 0xFFE0) && (marker <= 0xFFEF)) {
			if (skip_segment(&d.ds) < 0) {
				err = "Unable to skip tag 0xFFE*";
				goto done;
			}
		} else if (marker == 0xFFFE) {
			if (skip_segment(&d.ds) < 0) {
				err = "Unable to skip tag 0xFFFE";
				goto done;
			}
		} else {
			if ((marker >> 8) != 0xFF) {
				err = "Invalid tag";
				goto done;
			}
		}
		if (d.ds.idx + 2 > d.ds.len) {
			err = "Unexpected EOF while scanning markers";
			goto done;
		}
		marker = ds_get16(&d.ds);
	}
	/* ensure SOF valid */
	if (read_frame_header(&d.ds, &d.frame) < 0) {
		err = "Corrupt frame header";
		goto done;
	}

	d.xDim = d.frame.xDim;
	d.yDim = d.frame.yDim;
	d.precision = d.frame.precision;
	d.numComp = d.frame.numComp;
	// Lossless JPEG (T.81) sample precision P is 2..16. Guard before it drives
	// shift counts such as 1 << (precision - 1), which is undefined behavior for
	// P == 0 (negative shift) or P >= 33 (shift >= width of int).
	if (d.precision < 2 || d.precision > 16) {
		err = "Unsupported precision (expected 2..16)";
		goto done;
	}
	if (verbose)
		printMessage("jpeg ISO 10918-1:1994 T.81 %d×%d %d-bits %d components\n", d.xDim, d.yDim, d.precision, d.numComp);
	if (marker != 0xFFC3) {
		snprintf(errbuf, sizeof(errbuf),
				 "Unsupported compression (marker 0x%04X)", marker);
		err = errbuf;
		goto done;
	}
	/* parse until SOS */
	marker = ds_get16(&d.ds);
	while (marker != 0xFFDA) {
		if (marker == 0xFFC4) {
			if (read_DHT_and_build(&d.ds, d.huffTables) < 0) {
				err = "Unable to read DHT 0xFFC4";
				goto done;
			}
		} else if (marker == 0xFFDB) {
			if (skip_segment(&d.ds) < 0) {
				err = "Unable to skip DQT (0xFFDB)";
				goto done;
			}
		} else if ((marker >= 0xFFE0) && (marker <= 0xFFEF)) {
			if (skip_segment(&d.ds) < 0) {
				err = "Unable to skip tag 0xFFE*";
				goto done;
			}
		} else if (marker == 0xFFFE) {
			if (skip_segment(&d.ds) < 0) {
				err = "Unable to skip tag 0xFFFE";
				goto done;
			}
		} else {
			if ((marker >> 8) != 0xFF) {
				err = "Invalid tag";
				goto done;
			}
		}
		marker = ds_get16(&d.ds);
	}

	/* read scan header */
	if (read_scan_header(&d.ds, &d.scan) < 0) {
		err = "Corrupt scan header";
		goto done;
	}
	d.selection = d.scan.selection;
	if (d.scan.al >= d.precision) {
		err = "Invalid point transform";
		goto done;
	}
	if (isStrict) {
		bool isOK = (d.scan.numComp == d.numComp) && (d.selection >= 1) && (d.selection <= 7);
		for (int i = 0; isOK && (d.numComp > 1) && (i < d.numComp); i++)
			isOK = d.scan.components[i].scanCompSel == d.frame.components[i + 1].id;
		if (!isOK) {
			err = "Unsupported scan (predictor or components)";
			goto done;
		}
	}
	/* sanity: at least one DC huff table must be present */
	lnHufTables = 0;
	for (int t = 0; t < 4; ++t)
		if (d.huffTables[t][0].num_vals > 0)
			++lnHufTables;

	if (lnHufTables == 0) {
		err = "No DC Huffman table (DHT) found";
		goto done;
	}
	if (!((d.numComp == 1) || (d.numComp == 3 && d.precision == 8))) {
		err = "Only 1 and 3 component images supported";
		goto done;
	}
	npix = (size_t)d.xDim * (size_t)d.yDim;
	if (npix > SIZE_MAX / sizeof(uint16_t) / d.numComp) { // 32-bit size_t (WASM)
		err = "Image too large";
		goto done;
	}
	total_samples = npix * (size_t)d.numComp;
	all_output = (uint16_t *)malloc(total_samples ? total_samples * sizeof(uint16_t) : 1);
	// a row may be decoded past the end of the data (at most 31 bits a sample) before that is noticed
	if (!all_output || !openScan(&scan, d.ds.buf, d.ds.len, d.ds.idx, (size_t)d.xDim * d.numComp * 4 + 16)) {
		err = "Memory allocation failed";
		goto done;
	}

	/* If single SOS and multiple frame components, we will decode interleaved per-pixel */

	if (d.scan.numComp > 1) {
		/* Scan enumerates multiple components -> interleaved scan (typical). */
		do_interleaved = true;
	} else if (d.scan.numComp == d.numComp && d.scan.numComp > 1) {
		/* Single scan that lists all frame components -> interleaved. */
		do_interleaved = true;
	} else if (d.scan.numComp == 1 && d.numComp > 1) {
		/* Ambiguous: a single-scan entry but multiple frame components.
		   Heuristic: if there are fewer Huffman DC tables than components,
		   the encoder likely reused tables / interleaved — prefer interleaved.
		   If there are distinct tables for each component we can try per-plane. */
		if (lnHufTables < d.numComp)
			do_interleaved = true;
		else
			do_interleaved = false;
	} else {
		/* default fallback: per-plane decode */
		do_interleaved = false;
	}
	planes.width = d.xDim;
	planes.height = (d.xDim > 0) ? d.yDim : 0;
	planes.start = 1 << (d.precision - d.scan.al - 1);
	reader.next = scan.bytes;
	reader.buf = 0;
	reader.bits = 0;
	numPasses = do_interleaved ? 1 : d.numComp;
	compsPerPass = do_interleaved ? d.numComp : 1;
	for (int c = 0; c < d.numComp; ++c) {
		int scan_idx = find_scan_comp_idx_for_component(&d, d.frame.components[c + 1].id);
		const HuffTable *h = &d.huffTables[d.scan.components[scan_idx < 0 ? 0 : scan_idx].dcTabSel][0];
		planes.huff[c] = h;
		planes.plane[c] = all_output + c * npix;
	}
	if ((d.numComp == 1) && (planes.height > 0)) {
		bool isMulti = (d.selection < 2 || d.selection > 7) && (scan.numBits <= npix * 7); // predictor 1, <= 7 bits/sample
		if (npix >= kMinLargeMultiPixels)
			planes.mode = isMulti ? kModeMulti12 : kModePair12;
		else if ((npix >= 2048) && (scan.numBits <= npix * 7))
			planes.mode = isMulti ? kModeMulti10 : kModePair10;
		const TableCacheEntry *tables = getTables(planes.huff[0], planes.mode);
		planes.lookup[0] = tables->lookup;
		planes.multi = tables->multi;
		planes.pair2 = tables->pair2;
	} else {
		for (int c = 0; c < d.numComp; ++c) {
			buildLookup(planes.huff[c], stackLookups[c]);
			planes.lookup[c] = stackLookups[c];
		}
	}
	for (int pass = 0; pass < numPasses; ++pass) {
		if (pass > 0) {
			planes.huff[0] = planes.huff[pass];
			planes.lookup[0] = planes.lookup[pass];
			planes.plane[0] = planes.plane[pass];
		}
		int r = (compsPerPass == 3) ? decodePlanes<3>(d.selection, &planes, &reader, &scan, &numDecoded) : decodePlanes<1>(d.selection, &planes, &reader, &scan, &numDecoded);
		if (r == HB_OK)
			continue;
		if (isStrict || (r != HB_ERR_EOF) || !scan.isMarker) {
			err = do_interleaved ? "Decode interleaved failed" : "Decode planar failed";
			goto done;
		}
		// truncated image: keep the samples decoded, grey for the rest
		for (int c = 0; c < d.numComp; ++c) {
			size_t n = do_interleaved ? (numDecoded + d.numComp - 1 - c) / d.numComp : (numDecoded > c * npix) ? numDecoded - c * npix : 0;
			for (size_t i = n; i < npix; ++i)
				all_output[c * npix + i] = (uint16_t)planes.start;
		}
		break;
	}
	if (isStrict) {
		uint16_t used = 0;
		for (size_t i = 0; i < total_samples; ++i)
			used |= all_output[i];
		if (used >> (d.precision - d.scan.al)) {
			err = "Sample exceeds the precision";
			goto done;
		}
	}
	if (d.scan.al > 0) // point transform (T.81 H.2.1): scale the finished samples, never the predictions
		for (size_t i = 0; i < total_samples; ++i)
			all_output[i] <<= d.scan.al;
	/* Build final output */
	bytes_per_sample = (d.precision <= 8) ? 1 : 2;
	bytes_per_pixel = (size_t)bytes_per_sample * (size_t)d.numComp;
	out_len = npix * bytes_per_pixel;
	if (bytes_per_sample == 2) {
		out = (unsigned char *)all_output;
		all_output = NULL;
	} else {
		out = (unsigned char *)malloc(out_len ? out_len : 1);
	}
	if (!out) {
		err = "Memory allocation failed";
		goto done;
	}
	if (bytes_per_sample == 1) {
		if (d.numComp == 1) {
			for (size_t pix = 0; pix < npix; ++pix) {
				uint16_t v16 = all_output[pix];
				if (v16 > 0xFF)
					v16 = 0xFF;
				out[pix] = (uint8_t)(v16 & 0xFF);
			}
		} else {
			if (RETURN_PLANAR_DEFAULT) {
				/* Planar layout: [plane0 ... plane0_end][plane1 ...][plane2 ...] */
				for (int c = 0; c < d.numComp; ++c) {
					size_t plane_base = (size_t)c * npix;
					size_t out_plane_base = (size_t)c * npix;
					for (size_t pix = 0; pix < npix; ++pix) {
						uint16_t v16 = all_output[plane_base + pix];
						if (v16 > 0xFF)
							v16 = 0xFF;
						out[out_plane_base + pix] = (uint8_t)(v16 & 0xFF);
					}
				}
			} else {
				/* Interleaved RGBRGB... */
				for (size_t pix = 0; pix < npix; ++pix) {
					size_t base = pix * bytes_per_pixel;
					for (int c = 0; c < d.numComp; ++c) {
						uint16_t v16 = all_output[(size_t)c * npix + pix];
						if (v16 > 0xFF)
							v16 = 0xFF;
						out[base + (size_t)c] = (uint8_t)(v16 & 0xFF);
					}
				}
			}
		}
	}

	if (xDim)
		*xDim = d.xDim;
	if (yDim)
		*yDim = d.yDim;
	if (bits)
		*bits = d.precision;
	if (frames)
		*frames = d.numComp;
done:
	free(scan.bytes);
	decoder_free(&d);
	if (all_output) {
		free(all_output);
		all_output = NULL;
	}
	// Caller owns `buf`; do not free here.
	if (err) {
		if (out) {
			free(out);
			out = NULL;
		}
		printError("decode_JPEG_SOF_0XC3: %s\n", err);
		return NULL;
	}
	return out;
}

uint8_t *read_JPEG_SOF_0XC3(const char *fn, size_t *flen) {
	FILE *f = fopen(fn, "rb");
	if (f == NULL) {
		printError("Cannot open %s\n", fn);
		return NULL;
	}
	uint8_t *buf = NULL;
	long tlen = -1;
	if ((fseek(f, 0, SEEK_END) == 0) && ((tlen = ftell(f)) >= 0) && (fseek(f, 0, SEEK_SET) == 0))
		buf = (uint8_t *)malloc(tlen ? tlen : 1);
	if ((buf != NULL) && (fread(buf, 1, tlen, f) != (size_t)tlen)) {
		free(buf);
		buf = NULL;
	}
	fclose(f);
	*flen = (size_t)tlen;
	return buf;
}

// File-based public entry: reads the whole file into a buffer and forwards to the core. Preserves the existing API.
unsigned char *decode_JPEG_SOF_0XC3(const char *fn, int skipBytes, bool verbose,
									int *xDim, int *yDim, int *bits, int *frames, int diskBytes) {
	size_t flen;
	uint8_t *buf = (fn == NULL) ? NULL : read_JPEG_SOF_0XC3(fn, &flen);
	if (buf == NULL)
		return NULL;
	unsigned char *out = decode_JPEG_SOF_0XC3_core(buf, flen, skipBytes, verbose, xDim, yDim, bits, frames, diskBytes, false);
	free(buf);
	return out;
}

// Buffer-based public entry (issue 1017). Caller owns `buf` and frees it on return.
unsigned char *decode_JPEG_SOF_0XC3_mem(uint8_t *buf, size_t flen, int skipBytes, bool verbose,
										int *xDim, int *yDim, int *bits, int *frames, int diskBytes, bool isStrict) {
	return decode_JPEG_SOF_0XC3_core(buf, flen, skipBytes, verbose, xDim, yDim, bits, frames, diskBytes, isStrict);
}
