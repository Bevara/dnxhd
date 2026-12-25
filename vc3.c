/* See vc3.h. */

#include "vc3.h"
#include "vc3_tables.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

#define MAX_ROWS 512          /* of macroblocks */
#define MAX_PIXELS (1u << 27)
#define FAST_BITS 10
#define LONG_BITS 16

/* A code read in one look, two for the rare ones: the value, then its length in
 * the low 5 bits; 0 for what is not a code. */
typedef struct
{
	u16 fast[1 << FAST_BITS];
	u16 slow[1 << LONG_BITS];
} Codes;

struct Vc3
{
	Vc3Info info;
	const Vc3Profile *profile;    /* whose codes are in the tables below */
	Codes dc, ac, run;
	u16 *plane[3];
	size_t capacity, stride[3];
	unsigned int mb_width, mb_height; /* of the whole picture */
	u8 *is_rgb;                   /* one for each macroblock */
	size_t nb_mbs;
	int field_mbs;                /* the picture has macroblocks made of two fields */
};

typedef struct
{
	const Vc3Profile *profile;
	unsigned int rows;            /* of macroblocks, in this field or frame */
	size_t offset;                /* of the first one */
	int second_field;             /* 1: the bottom lines */
	int adaptive;
	int bias, shift, dc_shift;    /* of the dequantization */
} Unit;

static u32 rd16(const u8 *p)
{
	return p[0] << 8 | p[1];
}

static u32 rd32(const u8 *p)
{
	return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

/* ---- bits ---------------------------------------------------------------- */

typedef struct
{
	const u8 *p, *end;
	u64 cache;   /* the next bits, from the top */
	int left;    /* how many of them are there */
	int over;    /* bits read after the end */
} Bits;

static inline void refill(Bits *b)
{
	while (b->left <= 56)
	{
		if (b->p < b->end)
			b->cache |= (u64)*b->p++ << (56 - b->left);
		else
			b->over += 8;
		b->left += 8;
	}
}

static inline u32 show(const Bits *b, int n)
{
	return (u32)(b->cache >> (64 - n));
}

static inline void skip(Bits *b, int n)
{
	b->cache <<= n;
	b->left -= n;
}

static inline u32 get(Bits *b, int n)
{
	u32 v = show(b, n);
	skip(b, n);
	return v;
}

/* The end was passed by more than the bits read in advance. */
static inline int exhausted(const Bits *b)
{
	return b->over > b->left;
}

/* ---- codes --------------------------------------------------------------- */

static void add_code(Codes *c, u32 code, int len, u32 value)
{
	u32 i, first = code << (LONG_BITS - len), n = 1u << (LONG_BITS - len);
	u16 v = (u16)(value << 5 | len);
	for (i = 0; i < n; i++)
		c->slow[first + i] = v;
	if (len > FAST_BITS)
		return;
	first = code << (FAST_BITS - len);
	n = 1u << (FAST_BITS - len);
	for (i = 0; i < n; i++)
		c->fast[first + i] = v;
}

/* -1 when no code begins like this */
static inline int get_code(Bits *b, const Codes *c)
{
	u16 v = c->fast[show(b, FAST_BITS)];
	if (!v && !(v = c->slow[show(b, LONG_BITS)]))
		return -1;
	skip(b, v & 31);
	return v >> 5;
}

static void set_profile(Vc3 *d, const Vc3Profile *p, unsigned int depth)
{
	int i;
	/* one profile may have two depths, with more classes for the greater */
	if (d->profile == p && d->info.depth == depth)
		return;
	memset(&d->dc, 0, sizeof(d->dc));
	memset(&d->ac, 0, sizeof(d->ac));
	memset(&d->run, 0, sizeof(d->run));
	for (i = 0; i < (depth > 8 ? 14 : 12); i++)
		add_code(&d->dc, p->dc_codes[i], p->dc_bits[i], i);
	for (i = 0; i < 257; i++)
		add_code(&d->ac, p->ac_codes[i], p->ac_bits[i], i);
	for (i = 0; i < 62; i++)
		add_code(&d->run, p->run_codes[i], p->run_bits[i], p->run[i]);
	d->profile = p;
}

/* ---- inverse transform ---------------------------------------------------- */

/* The one of FFmpeg called "simple", so that the samples can be compared: its
 * constants depend on the depth. The sums are unsigned as damaged data overflows. */
typedef struct
{
	int w[8], row_shift, col_shift, dc_shift;
} Transform;

static const Transform transforms[3] = {
	{{0, 22725, 21407, 19266, 16383, 12873, 8867, 4520}, 11, 20, 3},
	{{0, 22725, 21407, 19265, 16384, 12873, 8867, 4520}, 12, 19, 2},
	{{0, 45451, 42813, 38531, 32767, 25746, 17734, 9041}, 16, 17, -1}
};

static inline void transform_8(const Transform *t, const int in[8], u32 a_bias, int shift, int out[8])
{
	const int *w = t->w;
	u32 e0 = (u32)w[4] * in[0] + a_bias, e4 = (u32)w[4] * in[4];
	u32 e2 = (u32)w[2] * in[2] + (u32)w[6] * in[6], e6 = (u32)w[6] * in[2] - (u32)w[2] * in[6];
	u32 a0 = e0 + e4 + e2, a1 = e0 - e4 + e6, a2 = e0 - e4 - e6, a3 = e0 + e4 - e2;
	u32 b0 = (u32)w[1] * in[1] + (u32)w[3] * in[3] + (u32)w[5] * in[5] + (u32)w[7] * in[7];
	u32 b1 = (u32)w[3] * in[1] - (u32)w[7] * in[3] - (u32)w[1] * in[5] - (u32)w[5] * in[7];
	u32 b2 = (u32)w[5] * in[1] - (u32)w[1] * in[3] + (u32)w[7] * in[5] + (u32)w[3] * in[7];
	u32 b3 = (u32)w[7] * in[1] - (u32)w[5] * in[3] + (u32)w[3] * in[5] - (u32)w[1] * in[7];
	out[0] = (int)(a0 + b0) >> shift;
	out[7] = (int)(a0 - b0) >> shift;
	out[1] = (int)(a1 + b1) >> shift;
	out[6] = (int)(a1 - b1) >> shift;
	out[2] = (int)(a2 + b2) >> shift;
	out[5] = (int)(a2 - b2) >> shift;
	out[3] = (int)(a3 + b3) >> shift;
	out[4] = (int)(a3 - b3) >> shift;
}

static void put_block(const Transform *t, int16_t *block, unsigned int depth, u16 *dst, size_t stride)
{
	int x, y, k, in[8], out[8], max = (1 << depth) - 1;
	u32 bias = (u32)t->w[4] * ((1 << (t->col_shift - 1)) / t->w[4]);

	for (y = 0; y < 8; y++)
	{
		int16_t *r = block + y * 8;
		if (!(r[1] | r[2] | r[3] | r[4] | r[5] | r[6] | r[7]))
		{
			int16_t v = (int16_t)(t->dc_shift >= 0 ? r[0] * (1 << t->dc_shift) : (r[0] + 1) >> 1);
			for (x = 0; x < 8; x++)
				r[x] = v;
			continue;
		}
		for (x = 0; x < 8; x++)
			in[x] = r[x];
		transform_8(t, in, 1u << (t->row_shift - 1), t->row_shift, out);
		for (x = 0; x < 8; x++)
			r[x] = (int16_t)out[x];
	}
	for (x = 0; x < 8; x++)
	{
		for (k = 0; k < 8; k++)
			in[k] = block[k * 8 + x];
		transform_8(t, in, bias, t->col_shift, out);
		for (k = 0; k < 8; k++)
			dst[k * stride + x] = (u16)(out[k] < 0 ? 0 : out[k] > max ? max : out[k]);
	}
}

/* ---- blocks --------------------------------------------------------------- */

static const u8 zigzag[64] = {
	0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
	12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
	35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
	58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

/* 0 when the block is damaged */
static int read_block(const Vc3 *d, const Unit *u, Bits *b, int *last_dc, const u8 *weights, u32 scale, int16_t block[64])
{
	const Vc3Profile *p = u->profile;
	int i = 0, len, code;

	memset(block, 0, 64 * sizeof(*block));
	refill(b);
	len = get_code(b, &d->dc);
	if (len < 0)
		return 0;
	if (len)
	{
		/* the first bit is 0 for the negative ones */
		int v = (int)get(b, len);
		if (!(v >> (len - 1)))
			v -= (1 << len) - 1;
		*last_dc = (int)((u32)*last_dc + (u32)v * (1u << u->dc_shift));
	}
	block[0] = (int16_t)*last_dc;

	for (;;)
	{
		int level, flags, negative;
		u32 q;
		refill(b);
		code = get_code(b, &d->ac);
		if (code < 0)
			return 0;
		if (code == p->eob)
			return 1;
		level = p->ac_info[2 * code];
		flags = p->ac_info[2 * code + 1];
		negative = (int)get(b, 1);
		if (flags & 1)
			level += (int)get(b, p->index_bits) << 7;
		if (flags & 2)
		{
			int run = get_code(b, &d->run);
			if (run < 0)
				return 0;
			i += run;
		}
		if (++i > 63)
			return 0;
		q = (u32)level * (scale * weights[i]) + (scale * weights[i] >> 1);
		if (u->bias < 32 || weights[i] != u->bias)
			q += u->bias;
		level = (int)q >> u->shift;
		block[zigzag[i]] = (int16_t)(negative ? -level : level);
	}
}

/* Where each block of a macroblock goes: plane, column and row, in blocks */
static const u8 places_422[8][3] = {{0, 0, 0}, {0, 1, 0}, {1, 0, 0}, {2, 0, 0}, {0, 0, 1}, {0, 1, 1}, {1, 0, 1}, {2, 0, 1}};
static const u8 places_444[12][3] = {{0, 0, 0}, {0, 1, 0}, {1, 0, 0}, {1, 1, 0}, {2, 0, 0}, {2, 1, 0},
	{0, 0, 1}, {0, 1, 1}, {1, 0, 1}, {1, 1, 1}, {2, 0, 1}, {2, 1, 1}};

/* 0 when the row is damaged */
static int read_row(Vc3 *d, const Unit *u, unsigned int row, const u8 *data, const u8 *end)
{
	const Vc3Info *info = &d->info;
	const Transform *t = &transforms[(info->depth - 8) / 2];
	const u8 (*places)[3] = info->chroma_444 ? places_444 : places_422;
	int nb_blocks = info->chroma_444 ? 12 : 8, dc[3], i;
	int fields = info->interlaced ? 1 : 0;
	unsigned int x;
	int16_t block[64];
	Bits b = {data, end, 0, 0, 0};

	dc[0] = dc[1] = dc[2] = 1 << (info->depth + 2);
	for (x = 0; x < d->mb_width; x++)
	{
		int by_field = 0, act;
		u32 scale;
		refill(&b);
		if (u->adaptive)
			by_field = (int)get(&b, 1);
		scale = get(&b, u->adaptive ? 10 : 11);
		act = (int)get(&b, 1);
		/* of a picture in red, green and blue, those that are not turned into Y'CbCr */
		if (info->chroma_444)
			d->is_rgb[((size_t)row << fields | u->second_field) * d->mb_width + x] = info->rgb && !act;
		for (i = 0; i < nb_blocks; i++)
		{
			int c = places[i][0], wide = c && !info->chroma_444 ? 8 : 16;
			size_t stride = d->stride[c], step = stride << fields;
			u16 *dst = d->plane[c] + (u->second_field ? stride : 0) + row * 16 * step + x * wide + places[i][1] * 8;
			if (!read_block(d, u, &b, &dc[c], c ? u->profile->chroma : u->profile->luma, scale, block) || exhausted(&b))
				return 0;
			if (by_field)
				put_block(t, block, info->depth, dst + places[i][2] * step, step * 2);
			else
				put_block(t, block, info->depth, dst + places[i][2] * 8 * step, step);
		}
	}
	return 1;
}

/* ---- frames --------------------------------------------------------------- */

static const Vc3Profile *find_profile(u32 cid)
{
	size_t i;
	for (i = 0; i < sizeof(vc3_profiles) / sizeof(*vc3_profiles); i++)
		if ((u32)vc3_profiles[i].cid == cid)
			return &vc3_profiles[i];
	return NULL;
}

/* The header of a frame or of a field. */
static int read_header(const u8 *p, size_t size, Vc3Info *info, Unit *u)
{
	static const u8 matrices[4] = {1, 9, 10, 2};
	u32 offset, rows, i;
	int variable;

	if (size < 0x280 || p[0] || p[1])
		return VC3_ERR_VARIANT;
	offset = rd16(p + 2);
	variable = p[4] == 3 && offset >= 0x280 && offset <= 0x2170 && !(offset & 3);
	if (!variable && !(offset == 0x280 && (p[4] == 1 || p[4] == 2)))
		return VC3_ERR_VARIANT;

	memset(info, 0, sizeof(*info));
	memset(u, 0, sizeof(*u));
	info->interlaced = p[5] & 2 ? 1 + (p[5] & 1) : 0;
	u->second_field = info->interlaced == 2;
	u->adaptive = p[6] >> 5 & 1;
	info->has_alpha = p[7] & 1;
	info->height = rd16(p + 0x18);
	info->width = rd16(p + 0x1a);
	info->depth = 6 + 2 * (p[0x21] >> 5);
	info->cid = (int)rd32(p + 0x28);
	info->matrix = matrices[p[0x2c] >> 1 & 3];
	info->chroma_444 = p[0x2c] >> 6 & 1;
	info->rgb = info->chroma_444 && (p[0x2c] & 1);
	u->profile = find_profile((u32)info->cid);
	if (!u->profile || info->depth < 8 || info->depth > 12
		|| (u->profile->depth && (unsigned int)u->profile->depth != info->depth)
		|| (info->chroma_444 && info->depth == 8) || size < u->profile->unit_size)
		return VC3_ERR_VARIANT;

	/* how the levels are rounded */
	u->dc_shift = info->depth == 12 ? 2 : 0;
	if (info->depth == 8)
		u->bias = 32, u->shift = 6;
	else if (info->depth == 10)
	{
		int fine = info->chroma_444 || info->cid == 1271;
		u->bias = fine ? 32 : 8;
		u->shift = fine ? 6 : 4;
	}
	else
		u->bias = info->chroma_444 ? 32 : 8, u->shift = 4;

	info->sar_num = info->sar_den = 1;
	if (u->profile->width && info->width != u->profile->width)
	{
		if (info->width)
			info->sar_num = info->width, info->sar_den = u->profile->width;
		info->width = u->profile->width;
	}
	rows = rd16(p + 0x16c);
	if (info->interlaced && (info->height + 15) >> 4 == rows)
		info->height *= 2;
	if (!info->width || !info->height || !rows || rows > MAX_ROWS || (u64)info->width * info->height > MAX_PIXELS
		|| rows << !!info->interlaced > (info->height + 15) >> 4 || (rows > 68 && !variable))
		return VC3_ERR_VARIANT;
	u->rows = rows;
	u->offset = rows > 68 ? 0x170 + rows * 4 : 0x280;
	if (size < u->offset)
		return VC3_ERR_VARIANT;
	for (i = 0; i < rows; i++)
		if (rd32(p + 0x170 + i * 4) < size - u->offset)
			return VC3_OK; /* one row at least can be read */
	return VC3_ERR_VARIANT;
}

int vc3_info(const u8 *data, size_t size, Vc3Info *info)
{
	Unit u;
	return read_header(data, size, info, &u);
}

/* The planes, black when they are new. */
static int set_size(Vc3 *d, const Vc3Info *info)
{
	unsigned int w = (info->width + 15) >> 4, h = (info->height + 15) >> 4;
	size_t luma = (size_t)w * h * 256, i;
	int c, same = d->plane[0] && d->mb_width == w && d->mb_height == h
		&& d->info.chroma_444 == info->chroma_444 && d->info.depth == info->depth;

	if (same)
		return 1;
	if (luma > d->capacity || (size_t)w * h > d->nb_mbs)
	{
		for (c = 0; c < 3; c++)
		{
			free(d->plane[c]);
			d->plane[c] = NULL;
		}
		free(d->is_rgb);
		d->capacity = d->nb_mbs = 0;
		d->is_rgb = malloc((size_t)w * h);
		for (c = 0; c < 3; c++)
			if (!(d->plane[c] = malloc(luma * sizeof(u16))))
				return 0;
		if (!d->is_rgb)
			return 0;
		d->capacity = luma;
		d->nb_mbs = (size_t)w * h;
	}
	d->mb_width = w;
	d->mb_height = h;
	for (c = 0; c < 3; c++)
	{
		u16 v = (u16)((c ? 128 : 16) << (info->depth - 8));
		d->stride[c] = (size_t)w * (c && !info->chroma_444 ? 8 : 16);
		for (i = 0; i < d->stride[c] * h * 16; i++)
			d->plane[c][i] = v;
	}
	memset(d->is_rgb, 0, d->nb_mbs);
	return 1;
}

int vc3_decode(Vc3 *d, const u8 *data, size_t size)
{
	Vc3Info info, second;
	Unit u;
	int field, bad = 0, first_is_bottom;
	int err = read_header(data, size, &info, &u);

	if (err)
		return err;
	if (!set_size(d, &info))
	{
		d->mb_width = d->mb_height = 0;
		return VC3_ERR_MEMORY;
	}
	set_profile(d, u.profile, info.depth);
	d->info = info;
	first_is_bottom = u.second_field;

	for (field = 0; field < (info.interlaced ? 2 : 1); field++)
	{
		unsigned int r;
		const u8 *end = data + size;
		if (field)
		{
			size_t unit = u.profile->unit_size ? u.profile->unit_size : size / 2;
			if (unit >= size || read_header(data + unit, size - unit, &second, &u)
				|| second.cid != info.cid || second.width != info.width || second.height != info.height
				|| second.depth != info.depth || second.chroma_444 != info.chroma_444 || !second.interlaced)
				return VC3_ERR_BITSTREAM;
			data += unit;
			size -= unit;
			u.second_field = !first_is_bottom;
		}
		for (r = 0; r < u.rows; r++)
		{
			u32 at = rd32(data + 0x170 + r * 4);
			if (at >= size - u.offset || !read_row(d, &u, r, data + u.offset + at, end))
				bad = 1;
		}
	}
	return bad ? VC3_ERR_BITSTREAM : VC3_OK;
}

const u16 *vc3_plane(const Vc3 *d, int plane, size_t *stride)
{
	*stride = d->stride[plane];
	return d->plane[plane];
}

void vc3_to_ycc(Vc3 *d, int full)
{
	/* BT.709 or BT.2020, whose weights of red and blue are these */
	double kr = d->info.matrix == 9 || d->info.matrix == 10 ? 0.2627 : 0.2126;
	double kb = d->info.matrix == 9 || d->info.matrix == 10 ? 0.0593 : 0.0722;
	double unit = 1 << (d->info.depth - 8), max = (1 << d->info.depth) - 1;
	double low = full ? 0 : 16 * unit, range = full ? max : 219 * unit;
	double sy = 219 * unit / range * 65536, sc = 224 * unit / range * 65536;
	int yr = (int)(kr * sy + .5), yb = (int)(kb * sy + .5), yg = (int)(sy + .5) - yr - yb;
	int br = (int)(kr / (2 - 2 * kb) * sc + .5), bb = (int)(sc / 2 + .5), bg = bb - br;
	int rb = (int)(kb / (2 - 2 * kr) * sc + .5), rr = (int)(sc / 2 + .5), rg = rr - rb;
	int lo = (int)low, ybias = (int)(16 * unit), cbias = (int)(128 * unit), top = (int)max;
	size_t mbs = (size_t)d->mb_width * d->mb_height, stride = d->stride[0], m;
	int fields = d->info.interlaced ? 1 : 0, x, y;

	if (!d->info.rgb)
		return;
	for (m = 0; m < mbs; m++)
	{
		size_t mx = m % d->mb_width, my = m / d->mb_width;
		size_t at = (fields ? (my >> 1) * 32 + (my & 1) : my * 16) * stride + mx * 16;
		if (!d->is_rgb[m])
			continue;
		d->is_rgb[m] = 0;
		for (y = 0; y < 16; y++, at += stride << fields)
			for (x = 0; x < 16; x++)
			{
				u16 *py = d->plane[0] + at + x, *pb = d->plane[1] + at + x, *pr = d->plane[2] + at + x;
				int64_t r = *py - lo, g = *pb - lo, b = *pr - lo;
				int v = (int)((yr * r + yg * g + yb * b + 32768) >> 16) + ybias;
				int cb = (int)((bb * b - br * r - bg * g + 32768) >> 16) + cbias;
				int cr = (int)((rr * r - rg * g - rb * b + 32768) >> 16) + cbias;
				*py = (u16)(v < 0 ? 0 : v > top ? top : v);
				*pb = (u16)(cb < 0 ? 0 : cb > top ? top : cb);
				*pr = (u16)(cr < 0 ? 0 : cr > top ? top : cr);
			}
	}
}

Vc3 *vc3_open(void)
{
	return calloc(1, sizeof(Vc3));
}

void vc3_close(Vc3 *d)
{
	int c;
	if (!d)
		return;
	for (c = 0; c < 3; c++)
		free(d->plane[c]);
	free(d->is_rgb);
	free(d);
}
