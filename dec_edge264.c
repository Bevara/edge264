/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / H.264 (ITU-T H.264 | MPEG-4 AVC) decoder filter
 *  built on edge264, a decoder of the Progressive High profile.
 *
 *  GPAC is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU Lesser General Public License as published by
 *  the Free Software Foundation; either version 2, or (at your option)
 *  any later version.
 *
 *  edge264 covers Constrained Baseline, Main and High, progressive only:
 *  CABAC, B slices, the 8x8 transform and custom scaling matrices, 8-bit
 *  4:2:0. Interlaced coding (PAFF, MBAFF), 4:2:2, 4:4:4 and more than 8 bits
 *  are not in the release this filter is built on; the library reports them
 *  as unsupported and the filter passes that on.
 *
 *  A link in a chain, as h264bsd is. Whatever produces the AVC pid - mp4dmx
 *  for an MP4 track, a reframer for a raw .264 - has parsed the SPS already,
 *  so the picture size is known at configure time, which is when the graph is
 *  resolved.
 *
 *  How the library shapes the code below:
 *
 *  - it takes one NAL unit at a time, starting at the nal_unit_type byte, with
 *    no start code; the length-prefixed NALs of an AVC pid are handed over
 *    as they are.
 *  - it answers ENOBUFS when its output slots are full: the ready pictures
 *    must be taken, then the same NAL given again.
 *  - pictures come out in display order, B pictures reordered. Each one gets
 *    the smallest presentation time still pending among the input samples,
 *    which is what display order means.
 *  - it is built without threads: n_threads = 0 decodes every slice in place,
 *    from the calling thread, which is the only thread a side module has.
 */
#include <errno.h>
#include <gpac/filters.h>
#include "edge264.h"

typedef struct
{
	u64 cts;
	u32 dur;
} E264Time;

typedef struct
{
	Edge264Decoder *dec;
	GF_FilterPid *ipid;
	GF_FilterPid *opid;
	/* cropped size of the pictures, as announced on the output pid */
	u32 width, height;
	/* bytes of the length prefix in front of each NAL, 0 for Annex-B */
	u32 nalu_size_len;
	/* presentation times of the samples given in, sorted, not yet output */
	E264Time *times;
	u32 nb_times, alloc_times;
	u64 last_cts;
	u32 last_dur;
	Bool warned;
	/* set once the library has refused a parameter set: nothing after it can
	 * decode, every slice would only be reported as invalid */
	Bool unsupported;
	GF_Filter *filter;
} GF_Edge264DecCtx;

static void e264_push_time(GF_Edge264DecCtx *ctx, u64 cts, u32 dur)
{
	u32 i;
	if (ctx->nb_times == ctx->alloc_times)
	{
		u32 n = ctx->alloc_times ? 2 * ctx->alloc_times : 32;
		E264Time *t = gf_realloc(ctx->times, n * sizeof(E264Time));
		if (!t)
			return;
		ctx->times = t;
		ctx->alloc_times = n;
	}
	i = ctx->nb_times;
	while (i && ctx->times[i - 1].cts > cts)
	{
		ctx->times[i] = ctx->times[i - 1];
		i--;
	}
	ctx->times[i].cts = cts;
	ctx->times[i].dur = dur;
	ctx->nb_times++;
}

static void e264_pop_time(GF_Edge264DecCtx *ctx, u64 *cts, u32 *dur)
{
	if (!ctx->nb_times)
	{
		/* more pictures than samples: keep the cadence going */
		*cts = ctx->last_cts + ctx->last_dur;
		*dur = ctx->last_dur;
	}
	else
	{
		*cts = ctx->times[0].cts;
		*dur = ctx->times[0].dur;
		ctx->nb_times--;
		memmove(ctx->times, ctx->times + 1, ctx->nb_times * sizeof(E264Time));
	}
	ctx->last_cts = *cts;
	ctx->last_dur = *dur;
}

static GF_Err e264_send_frame(GF_Edge264DecCtx *ctx, const Edge264Frame *frm)
{
	u32 y, w, h, wc, hc;
	u8 *out;
	u64 cts;
	u32 dur;
	GF_FilterPacket *pck;

	if ((frm->bit_depth_Y != 8) || (frm->bit_depth_C != 8))
	{
		if (!ctx->warned)
			GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[edge264] %d-bit pictures are not supported\n", frm->bit_depth_Y));
		ctx->warned = GF_TRUE;
		return GF_NOT_SUPPORTED;
	}
	w = frm->width_Y;
	h = frm->height_Y;
	wc = frm->width_C;
	hc = frm->height_C;
	if ((wc != (w + 1) / 2) || (hc != (h + 1) / 2))
	{
		if (!ctx->warned)
			GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[edge264] only 4:2:0 pictures are supported\n"));
		ctx->warned = GF_TRUE;
		return GF_NOT_SUPPORTED;
	}
	if ((w != ctx->width) || (h != ctx->height))
	{
		ctx->width = w;
		ctx->height = h;
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_WIDTH, &PROP_UINT(w));
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_HEIGHT, &PROP_UINT(h));
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE, &PROP_UINT(w));
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE_UV, &PROP_UINT(wc));
	}

	pck = gf_filter_pck_new_alloc(ctx->opid, w * h + 2 * wc * hc, &out);
	if (!pck)
		return GF_OUT_OF_MEM;
	for (y = 0; y < h; y++)
		memcpy(out + y * w, frm->samples[0] + y * frm->stride_Y, w);
	out += w * h;
	for (y = 0; y < hc; y++)
		memcpy(out + y * wc, frm->samples[1] + y * frm->stride_C, wc);
	out += wc * hc;
	for (y = 0; y < hc; y++)
		memcpy(out + y * wc, frm->samples[2] + y * frm->stride_C, wc);

	e264_pop_time(ctx, &cts, &dur);
	gf_filter_pck_set_cts(pck, cts);
	gf_filter_pck_set_dts(pck, cts);
	if (dur)
		gf_filter_pck_set_duration(pck, dur);
	/* a decoded picture depends on no other */
	gf_filter_pck_set_sap(pck, GF_FILTER_SAP_1);
	return gf_filter_pck_send(pck);
}

/* Take every picture that is ready. borrow = 0: the picture stays valid until
 * the next call to edge264_decode_NAL, and it is copied out before that. */
static GF_Err e264_drain(GF_Edge264DecCtx *ctx)
{
	Edge264Frame frm;
	while (!edge264_get_frame(ctx->dec, &frm, 0))
	{
		GF_Err e = e264_send_frame(ctx, &frm);
		if (e)
			return e;
	}
	return GF_OK;
}

static GF_Err e264_decode_nal(GF_Edge264DecCtx *ctx, const u8 *nal, const u8 *end)
{
	while (1)
	{
		int res = edge264_decode_NAL(ctx->dec, nal, end, NULL, NULL);
		GF_Err e = e264_drain(ctx);
		if (e)
			return e;
		switch (res)
		{
		case ENOBUFS:
			/* the pictures were taken above, give the same NAL again */
			continue;
		case ENOMEM:
			return GF_OUT_OF_MEM;
		case ENOTSUP:
			GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[edge264] unsupported stream - edge264 decodes progressive 8-bit 4:2:0 H.264 only (no PAFF, MBAFF, 4:2:2, 4:4:4, high bit depth)\n"));
			ctx->unsupported = GF_TRUE;
			return GF_NOT_SUPPORTED;
		case EBADMSG:
			GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[edge264] invalid NAL unit, decoding goes on\n"));
			return GF_OK;
		default:
			return GF_OK;
		}
	}
}

/* An empty NAL makes all buffered pictures ready, until ENODATA. */
static GF_Err e264_flush(GF_Edge264DecCtx *ctx)
{
	static const u8 none[1] = {0};
	int res;
	do
	{
		res = edge264_decode_NAL(ctx->dec, none, none, NULL, NULL);
		GF_Err e = e264_drain(ctx);
		if (e)
			return e;
	} while (res != ENODATA && res != EINVAL && res != ENOMEM);
	return GF_OK;
}

/* Parameter sets out of an avcC: version, profile, compatibility, level, then
 * the length size, then the SPS array and the PPS array, each a count followed
 * by u16-length NALs. Parsed here, the layout being a handful of bytes, which
 * keeps the module's imports to the filter API. */
static GF_Err e264_send_dsi(GF_Edge264DecCtx *ctx, const u8 *dsi, u32 dsi_size)
{
	u32 i, count, pos = 5;
	if (dsi_size < 7)
		return GF_NON_COMPLIANT_BITSTREAM;
	ctx->nalu_size_len = (dsi[4] & 0x03) + 1;
	count = dsi[pos++] & 0x1F;
	for (i = 0; i < 2; i++)
	{
		while (count--)
		{
			u32 nal_size;
			GF_Err e;
			if (pos + 2 > dsi_size)
				return GF_NON_COMPLIANT_BITSTREAM;
			nal_size = ((u32)dsi[pos] << 8) | dsi[pos + 1];
			pos += 2;
			if (pos + nal_size > dsi_size)
				return GF_NON_COMPLIANT_BITSTREAM;
			e = e264_decode_nal(ctx, dsi + pos, dsi + pos + nal_size);
			if (e)
				return e;
			pos += nal_size;
		}
		if (pos >= dsi_size)
			break;
		count = dsi[pos++];
	}
	return GF_OK;
}

static GF_Err e264_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	const GF_PropertyValue *p;
	GF_Edge264DecCtx *ctx = gf_filter_get_udta(filter);

	if (is_remove)
	{
		if (ctx->opid)
		{
			gf_filter_pid_remove(ctx->opid);
			ctx->opid = NULL;
		}
		ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_CODECID);
	if (!p || (p->value.uint != GF_CODECID_AVC))
		return GF_NOT_SUPPORTED;

	ctx->ipid = pid;
	gf_filter_pid_set_framing_mode(pid, GF_TRUE);
	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);

	/* The upstream parser knows the picture size already: announcing it now is
	 * what lets the resolver see a complete raw video pid and put an encoder
	 * or the compositor behind us, rather than a muxer taking the raw pid. */
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_WIDTH);
	if (p)
		ctx->width = p->value.uint;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_HEIGHT);
	if (p)
		ctx->height = p->value.uint;
	if (!ctx->width || !ctx->height)
		return GF_NOT_SUPPORTED;

	gf_filter_pid_copy_properties(ctx->opid, ctx->ipid);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_VISUAL));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_WIDTH, &PROP_UINT(ctx->width));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_HEIGHT, &PROP_UINT(ctx->height));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE, &PROP_UINT(ctx->width));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE_UV, &PROP_UINT((ctx->width + 1) / 2));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_PIXFMT, &PROP_UINT(GF_PIXEL_YUV));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_DECODER_CONFIG, NULL);

	/* a stream handed over without an avcC carries Annex-B start codes */
	ctx->nalu_size_len = 0;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_DECODER_CONFIG);
	if (p && p->value.data.ptr && p->value.data.size)
		/* GF_NOT_SUPPORTED here lets the session try another decoder */
		return e264_send_dsi(ctx, p->value.data.ptr, p->value.data.size);
	return GF_OK;
}

static GF_Err e264_process(GF_Filter *filter)
{
	const u8 *data, *end;
	u32 size;
	GF_Err e = GF_OK;
	GF_FilterPacket *pck;
	GF_Edge264DecCtx *ctx = gf_filter_get_udta(filter);

	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			e264_flush(ctx);
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}

	data = gf_filter_pck_get_data(pck, &size);
	if (!data || !size)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OK;
	}
	if (ctx->unsupported)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OK;
	}
	end = data + size;
	e264_push_time(ctx, gf_filter_pck_get_cts(pck), gf_filter_pck_get_duration(pck));

	if (ctx->nalu_size_len)
	{
		while (!e && (data + ctx->nalu_size_len <= end))
		{
			u32 i, nal_size = 0;
			for (i = 0; i < ctx->nalu_size_len; i++)
				nal_size = (nal_size << 8) | data[i];
			data += ctx->nalu_size_len;
			if (!nal_size || (nal_size > (u32)(end - data)))
				break;
			e = e264_decode_nal(ctx, data, data + nal_size);
			data += nal_size;
		}
	}
	else
	{
		/* Annex-B: each NAL runs from past its start code to the next one */
		const u8 *nal = edge264_find_start_code(data, end, 0);
		while (!e && (nal < end))
		{
			const u8 *next;
			nal += 3;
			next = edge264_find_start_code(nal, end, 0);
			/* a four-byte start code leaves its leading zero on our side */
			e = e264_decode_nal(ctx, nal, (next < end && next > nal && !next[-1]) ? next - 1 : next);
			nal = next;
		}
	}
	gf_filter_pid_drop_packet(ctx->ipid);
	if (e == GF_NOT_SUPPORTED)
	{
		/* a parameter set sent in band was refused */
		gf_filter_setup_failure(filter, e);
		return GF_OK;
	}
	return e;
}

static GF_Err e264_initialize(GF_Filter *filter)
{
	GF_Edge264DecCtx *ctx = gf_filter_get_udta(filter);
	/* n_threads = 0: no worker, slices are decoded in the calling thread */
	ctx->dec = edge264_alloc(0, NULL, NULL, 0, NULL, NULL, NULL);
	if (!ctx->dec)
	{
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[edge264] failed to initialize decoder\n"));
		return GF_OUT_OF_MEM;
	}
	return GF_OK;
}

static void e264_finalize(GF_Filter *filter)
{
	GF_Edge264DecCtx *ctx = gf_filter_get_udta(filter);
	edge264_free(&ctx->dec);
	if (ctx->times)
		gf_free(ctx->times);
}

static const GF_FilterCapability e264Caps[] =
	{
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_CODECID_AVC),
		CAP_BOOL(GF_CAPS_INPUT_EXCLUDED, GF_PROP_PID_UNFRAMED, GF_TRUE),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW)};

GF_FilterRegister e264Register = {
	.name = "edge264",
	GF_FS_SET_DESCRIPTION("H.264 decoder (edge264)")
		GF_FS_SET_HELP("This filter decodes ITU-T H.264 | MPEG-4 AVC through the edge264 library: Constrained Baseline, Main and High profiles, progressive, 8-bit 4:2:0. It takes a framed AVC pid, as produced by mp4dmx from an MP4 track. Interlaced streams, 4:2:2, 4:4:4 and high bit depths are reported as unsupported.")
			.private_size = sizeof(GF_Edge264DecCtx),
	.priority = 1,
	SETCAPS(e264Caps),
	.initialize = e264_initialize,
	.finalize = e264_finalize,
	.configure_pid = e264_configure_pid,
	.process = e264_process,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE edge264_register(GF_FilterSession *session)
{
	return &e264Register;
}

#include "filter_register.h"
__attribute__((constructor))
void register_edge264(void)
{
	gf_filter_auto_register("edge264", edge264_register);
}
