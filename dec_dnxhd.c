/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / VC-3 (Avid DNxHD and DNxHR) decoder filter.
 *
 *  The pictures come from QuickTime (isobmff) or MXF (mxfdmx) files. The decoder
 *  is in vc3.c; this file connects it to the pids, and reduces its 4:2:2 or 4:4:4
 *  samples of 8 to 12 bits to the 8-bit 4:2:0 that the video encoders take: the
 *  samples stay Y'CbCr from end to end, with their matrix. Red, green and blue
 *  become Y'CbCr. The alpha channel has no path to the encoders and is dropped.
 */

#include <emscripten/emscripten.h>
#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>

#include "vc3.h"

/* As MP4 files name them, when the parser does not know they are DNxHD */
#define CODECID_AVDN GF_4CC('A', 'V', 'd', 'n')
#define CODECID_AVDH GF_4CC('A', 'V', 'd', 'h')

typedef struct
{
	GF_FilterPid *ipid, *opid;
	Vc3 *dec;
	Vc3Info info;
	u32 width, height; /* of the output: even */
	u32 nb_bad;
	int range; /* of the container: 0 not given, 1 studio, 2 full */
} GF_DNxHDCtx;

static void dnxhddec_set_size(GF_DNxHDCtx *ctx, u32 width, u32 height)
{
	/* A picture has whole macroblocks under it: the column or the row that
	 * makes an odd dimension even exists. */
	ctx->width = (width + 1) & ~1;
	ctx->height = (height + 1) & ~1;
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_WIDTH, &PROP_UINT(ctx->width));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_HEIGHT, &PROP_UINT(ctx->height));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE, &PROP_UINT(ctx->width));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE_UV, &PROP_UINT(ctx->width / 2));
}

/* The range of the levels: from the container, or from the box that Avid adds to
 * the description of a QuickTime track. */
static int dnxhddec_range(GF_FilterPid *pid)
{
	const GF_PropertyValue *p = gf_filter_pid_get_property(pid, GF_PROP_PID_COLR_RANGE);
	u32 i;
	if (p)
		return p->value.boolean ? 2 : 1;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_DECODER_CONFIG);
	if (!p || !p->value.data.ptr)
		return 0;
	for (i = 0; i + 16 <= p->value.data.size; i++)
	{
		const u8 *d = p->value.data.ptr + i;
		if (!memcmp(d, "ACLRACLR0001", 12))
			return !d[12] && !d[13] && !d[14] && (d[15] == 1 || d[15] == 2) ? d[15] : 0;
	}
	return 0;
}

static GF_Err dnxhddec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	GF_DNxHDCtx *ctx = gf_filter_get_udta(filter);
	const GF_PropertyValue *w, *h;

	if (is_remove)
	{
		if (ctx->opid)
			gf_filter_pid_remove(ctx->opid);
		ctx->opid = ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;

	ctx->ipid = pid;
	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);
	if (!ctx->dec)
		ctx->dec = vc3_open();
	if (!ctx->opid || !ctx->dec)
		return GF_OUT_OF_MEM;
	memset(&ctx->info, 0, sizeof(ctx->info));
	ctx->range = dnxhddec_range(pid);

	gf_filter_pid_copy_properties(ctx->opid, pid);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_VISUAL));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_PIXFMT, &PROP_UINT(GF_PIXEL_YUV));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_DECODER_CONFIG, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_BIT_DEPTH_Y, NULL);
	if (ctx->range)
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_COLR_RANGE, &PROP_BOOL(ctx->range == 2));
	w = gf_filter_pid_get_property(pid, GF_PROP_PID_WIDTH);
	h = gf_filter_pid_get_property(pid, GF_PROP_PID_HEIGHT);
	if (w && h)
		dnxhddec_set_size(ctx, w->value.uint, h->value.uint);
	return GF_OK;
}

/* What the frames say, when it changes: it is nearly always on the first. */
static void dnxhddec_new_info(GF_DNxHDCtx *ctx, const Vc3Info *info)
{
	if (info->width != ctx->info.width || info->height != ctx->info.height)
	{
		dnxhddec_set_size(ctx, info->width, info->height);
		/* the container comes first for the shape of the pixels */
		if (info->sar_num != info->sar_den && !gf_filter_pid_get_property(ctx->ipid, GF_PROP_PID_SAR))
			gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAR, &PROP_FRAC_INT(info->sar_num, info->sar_den));
	}
	if (info->matrix != ctx->info.matrix || info->rgb != ctx->info.rgb)
	{
		/* Same numbering as the properties'. A picture in red, green and blue is
		 * turned into BT.709 when it does not say what it is. */
		u32 matrix = info->rgb && info->matrix == 2 ? 1 : info->matrix;
		if (matrix != 2)
		{
			gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_COLR_MX, &PROP_UINT(matrix));
			/* older encoders wrote BT.709 whatever the primaries were */
			if (!gf_filter_pid_get_property(ctx->ipid, GF_PROP_PID_COLR_PRIMARIES))
				gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_COLR_PRIMARIES, &PROP_UINT(matrix == 1 ? 1 : 9));
			if (!gf_filter_pid_get_property(ctx->ipid, GF_PROP_PID_COLR_TRANSFER))
				gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_COLR_TRANSFER, &PROP_UINT(matrix == 1 ? 1 : 2));
		}
		if (info->rgb || !ctx->range)
			gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_COLR_RANGE, &PROP_BOOL(GF_FALSE));
	}
	if (info->has_alpha && !ctx->info.has_alpha)
		GF_LOG(GF_LOG_INFO, GF_LOG_CODEC, ("[DNxHDDec] The alpha channel is dropped\n"));
	ctx->info = *info;
}

static GFINLINE u8 to_8_bits(u32 sum, u32 shift)
{
	u32 v = shift ? (sum + (1 << (shift - 1))) >> shift : sum;
	return v > 255 ? 255 : (u8)v;
}

static void dnxhddec_output(const GF_DNxHDCtx *ctx, u8 *out)
{
	size_t stride;
	const u16 *plane = vc3_plane(ctx->dec, 0, &stride);
	u32 x, y, w = ctx->width / 2, h = ctx->height / 2, c, shift = ctx->info.depth - 8;

	for (y = 0; y < ctx->height; y++, plane += stride)
		for (x = 0; x < ctx->width; x++)
			*out++ = to_8_bits(plane[x], shift);

	for (c = 1; c < 3; c++)
	{
		plane = vc3_plane(ctx->dec, c, &stride);
		for (y = 0; y < h; y++)
		{
			/* A row of colour for two of the picture. In an interlaced one, they
			 * are of the same field: rows 0 and 2, 1 and 3, 4 and 6... */
			u32 first = ctx->info.interlaced ? (y & ~1) * 2 + (y & 1) : y * 2;
			const u16 *a = plane + first * stride, *b = a + (ctx->info.interlaced ? 2 : 1) * stride;

			if (!ctx->info.chroma_444)
			{
				for (x = 0; x < w; x++)
					*out++ = to_8_bits(a[x] + b[x], shift + 1);
				continue;
			}
			/* 4:2:0 colour is level with the even columns */
			for (x = 0; x < w; x++)
			{
				u32 at = x * 2, before = at ? at - 1 : 0;
				*out++ = to_8_bits(a[before] + 2 * a[at] + a[at + 1] + b[before] + 2 * b[at] + b[at + 1], shift + 3);
			}
		}
	}
}

static GF_Err dnxhddec_process(GF_Filter *filter)
{
	GF_DNxHDCtx *ctx = gf_filter_get_udta(filter);
	GF_FilterPacket *pck, *dst;
	Vc3Info info;
	const u8 *data;
	u32 size;
	u8 *out;
	int err;

	if (!ctx->ipid)
		return GF_OK;
	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			if (ctx->nb_bad)
				GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[DNxHDDec] %u damaged frames\n", ctx->nb_bad));
			ctx->nb_bad = 0;
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}

	data = gf_filter_pck_get_data(pck, &size);
	err = data ? vc3_info(data, size, &info) : VC3_ERR_VARIANT;
	if (!err)
		err = vc3_decode(ctx->dec, data, size);
	if (err == VC3_ERR_MEMORY || err == VC3_ERR_VARIANT)
	{
		/* nothing to show for this one */
		if (!ctx->nb_bad)
			GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[DNxHDDec] %s\n", err == VC3_ERR_MEMORY ? "Out of memory" : "Not a VC-3 frame, or a profile that is not known"));
		ctx->nb_bad++;
		gf_filter_pid_drop_packet(ctx->ipid);
		return err == VC3_ERR_MEMORY ? GF_OUT_OF_MEM : GF_OK;
	}
	if (err)
		ctx->nb_bad++; /* what could be read is in the picture */
	dnxhddec_new_info(ctx, &info);
	/* the levels of such a picture are those of video, unless something else is said */
	if (info.rgb)
		vc3_to_ycc(ctx->dec, ctx->range ? ctx->range == 2 : info.matrix == 2);

	dst = gf_filter_pck_new_alloc(ctx->opid, ctx->width * ctx->height * 3 / 2, &out);
	if (!dst)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OUT_OF_MEM;
	}
	dnxhddec_output(ctx, out);
	gf_filter_pck_merge_properties(pck, dst);
	gf_filter_pck_set_sap(dst, GF_FILTER_SAP_1);
	gf_filter_pck_set_dependency_flags(dst, 0);
	gf_filter_pck_send(dst);
	gf_filter_pid_drop_packet(ctx->ipid);
	return GF_OK;
}

static void dnxhddec_finalize(GF_Filter *filter)
{
	GF_DNxHDCtx *ctx = gf_filter_get_udta(filter);
	vc3_close(ctx->dec);
	ctx->dec = NULL;
}

static const GF_FilterCapability DNxHDDecCaps[] = {
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_CODECID_DNXHD),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, CODECID_AVDN),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, CODECID_AVDH),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
};

GF_FilterRegister DNxHDDecRegister = {
	.name = "dnxhddec",
	GF_FS_SET_DESCRIPTION("Avid DNxHD and DNxHR decoder")
	GF_FS_SET_HELP("This filter decodes VC-3 (SMPTE ST 2019-1), known as Avid DNxHD and DNxHR, 4:2:2 or 4:4:4, 8 to 12 bits, progressive or interlaced, to YUV 4:2:0, 8 bits. The alpha channel is dropped.")
	.private_size = sizeof(GF_DNxHDCtx),
	SETCAPS(DNxHDDecCaps),
	.configure_pid = dnxhddec_configure_pid,
	.process = dnxhddec_process,
	.finalize = dnxhddec_finalize,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE dnxhddec_register(GF_FilterSession *session)
{
	return &DNxHDDecRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_dnxhddec(void) {
	gf_filter_auto_register("dnxhddec", dnxhddec_register);
}
