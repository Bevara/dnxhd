/*
 *  Decoder for VC-3 (SMPTE ST 2019-1), known as Avid DNxHD and DNxHR.
 *
 *  Written after libavcodec/dnxhddec.c of FFmpeg, whose samples it gives:
 *  Copyright (c) 2007 SmartJog S.A., Baptiste Coudurier; (c) 2011 MirriAd Ltd;
 *  (c) 2015 Christophe Gisquet; under the LGPL, version 2.1 or later.
 *
 *  It is kept free of any GPAC or emscripten dependency, so it can be compiled
 *  and tested natively. The alpha channel is skipped.
 */

#ifndef _VC3_H_
#define _VC3_H_

#include <stddef.h>

typedef struct Vc3 Vc3;

typedef struct
{
	int cid;                     /* compression identifier: 1235 to 1274 */
	unsigned int width, height;  /* of the whole picture, both fields */
	unsigned int depth;          /* 8, 10 or 12 bits */
	int chroma_444;              /* 4:4:4, otherwise 4:2:2 */
	int rgb;                     /* red, green and blue; macroblocks may be Y'CbCr nonetheless, see vc3_to_ycc */
	int interlaced;              /* 0, 1 when the top field comes first, 2 when the bottom one does */
	int has_alpha;
	unsigned int sar_num, sar_den; /* of the profiles that store fewer columns than they show */
	unsigned int matrix;         /* as in ITU-T H.273: 1, 9, 10, or 2 when not given */
} Vc3Info;

#define VC3_OK              0
#define VC3_ERR_MEMORY     -1
#define VC3_ERR_BITSTREAM  -2   /* damaged: what could be read is in the picture */
#define VC3_ERR_VARIANT    -3   /* not VC-3, or a profile not known here */

Vc3 *vc3_open(void);

/* Reads the header of a frame. Either VC3_OK or VC3_ERR_VARIANT. */
int vc3_info(const unsigned char *data, size_t size, Vc3Info *info);

/* Decodes a frame. Frames do not depend on one another; the places that cannot
 * be read keep what the frame before had there. */
int vc3_decode(Vc3 *dec, const unsigned char *data, size_t size);

/* A plane of the picture, 0 to 2 for Y, Cb and Cr, or for R, G and B; stride is
 * in samples. Valid until the next call to vc3_decode. */
const unsigned short *vc3_plane(const Vc3 *dec, int plane, size_t *stride);

/* Turns the red, green and blue macroblocks of the picture into Y'CbCr of the
 * same depth, studio range. full: they go from 0 to the maximum. */
void vc3_to_ycc(Vc3 *dec, int full);

void vc3_close(Vc3 *dec);

#endif
