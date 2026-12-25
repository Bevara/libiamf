/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / IAMF decoder filter, based on libiamf, of the
 *  Alliance for Open Media.
 *
 *  IAMF describes a mix: beds of loudspeakers, sound fields and voices, coded in
 *  Opus, AAC, FLAC or PCM, with their gains. The library decodes them all and
 *  renders the mix for two loudspeakers. The stream comes either bare, a whole
 *  .iamf file in one packet, or from an MP4 file, with its descriptors in the
 *  configuration of the track. ia_reader.c drives the library; this file only
 *  sees GPAC.
 */

#include <emscripten/emscripten.h>
#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>

#include "ia_reader.h"

typedef struct
{
	GF_FilterPid *ipid, *opid;
	IaReader *ia;
	IaInfo info;
	Bool whole_file;
	u32 crc;         /* of the descriptors of the track */
	size_t at;       /* in the packet of a whole file */
	u64 cts;
	u32 nb_bad;
} GF_IAMFDecCtx;

static void iamfdec_close(GF_IAMFDecCtx *ctx)
{
	ia_close(ctx->ia);
	ctx->ia = NULL;
}

static void iamfdec_set_format(GF_IAMFDecCtx *ctx, u32 rate)
{
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(rate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(rate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(2));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT, &PROP_LONGUINT(GF_AUDIO_CH_FRONT_LEFT | GF_AUDIO_CH_FRONT_RIGHT));
}

/* Reads the descriptors at the beginning of data. */
static GF_Err iamfdec_open(GF_IAMFDecCtx *ctx, const u8 *data, u32 size, size_t *used)
{
	int err;
	u32 rate = ctx->info.rate;
	iamfdec_close(ctx);
	ctx->ia = ia_open(data, size, used, -1, 0, &err);
	if (!ctx->ia)
	{
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[IAMFDec] %s\n", err == IA_ERR_MEMORY ? "Out of memory" : "Not an IAMF stream, or no mix that can be rendered"));
		return err == IA_ERR_MEMORY ? GF_OUT_OF_MEM : GF_NON_COMPLIANT_BITSTREAM;
	}
	ia_info(ctx->ia, &ctx->info);
	GF_LOG(GF_LOG_INFO, GF_LOG_CODEC, ("[IAMFDec] %u element(s)%s in %s, rendered in stereo at %u Hz\n", ctx->info.elements, ctx->info.ambisonics ? " with ambisonics" : "", ctx->info.codec, ctx->info.rate));
	/* the time goes on in the units of the new rate */
	if (rate && rate != ctx->info.rate)
		ctx->cts = ctx->cts * ctx->info.rate / rate;
	iamfdec_set_format(ctx, ctx->info.rate);
	return GF_OK;
}

static GF_Err iamfdec_flush(GF_IAMFDecCtx *ctx);

static GF_Err iamfdec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	GF_IAMFDecCtx *ctx = gf_filter_get_udta(filter);
	const GF_PropertyValue *p;

	if (is_remove)
	{
		iamfdec_close(ctx);
		if (ctx->opid)
			gf_filter_pid_remove(ctx->opid);
		ctx->opid = NULL;
		ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;

	p = gf_filter_pid_get_property(pid, GF_PROP_PID_STREAM_TYPE);
	ctx->whole_file = p && p->value.uint == GF_STREAM_FILE;
	ctx->ipid = pid;
	gf_filter_pid_set_framing_mode(pid, GF_TRUE);
	if (!ctx->opid)
	{
		ctx->opid = gf_filter_pid_new(filter);
		if (!ctx->opid)
			return GF_OUT_OF_MEM;
	}
	if (!ctx->whole_file)
		gf_filter_pid_copy_properties(ctx->opid, pid);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_AUDIO));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_AUDIO_FORMAT, &PROP_UINT(GF_AUDIO_FMT_S16));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_DECODER_CONFIG, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_BITRATE, NULL);
	/* the library already cuts what the encoder added at the beginning */
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_DELAY, NULL);

	if (!ctx->whole_file && (p = gf_filter_pid_get_property(pid, GF_PROP_PID_DECODER_CONFIG)) && p->value.data.ptr)
	{
		/* a version, the size of the descriptors in groups of 7 bits, and them */
		const u8 *d = p->value.data.ptr;
		u32 size = p->value.data.size, i = 1;
		u32 crc = gf_crc_32(d, size);
		size_t used;
		if (ctx->ia && crc == ctx->crc)
			return GF_OK;
		if (ctx->ia)
			iamfdec_flush(ctx);
		while (i < size && (d[i] & 0x80))
			i++;
		i++;
		if (i >= size || iamfdec_open(ctx, d + i, size - i, &used) != GF_OK)
			return GF_NOT_SUPPORTED;
		ctx->crc = crc;
	}
	else if (!ctx->ia)
		iamfdec_set_format(ctx, 48000);
	return GF_OK;
}

static GF_Err iamfdec_send(GF_IAMFDecCtx *ctx, const int16_t *pcm, u32 samples)
{
	u8 *out;
	GF_FilterPacket *dst = gf_filter_pck_new_alloc(ctx->opid, samples * 4, &out);
	if (!dst)
		return GF_OUT_OF_MEM;
	memcpy(out, pcm, samples * 4);
	gf_filter_pck_set_cts(dst, ctx->cts);
	gf_filter_pck_set_duration(dst, samples);
	gf_filter_pck_set_sap(dst, GF_FILTER_SAP_1);
	ctx->cts += samples;
	return gf_filter_pck_send(dst);
}

/* What the decoder and the limiter still hold. */
static GF_Err iamfdec_flush(GF_IAMFDecCtx *ctx)
{
	const int16_t *pcm;
	size_t used;
	int got = ctx->ia ? ia_decode(ctx->ia, NULL, 0, &used, &pcm) : 0;
	return got > 0 ? iamfdec_send(ctx, pcm, got) : GF_OK;
}

/* Decodes data until it is used up, or until about a second of sound is made. */
static GF_Err iamfdec_decode(GF_IAMFDecCtx *ctx, const u8 *data, u32 size, size_t *at)
{
	u64 stop = ctx->cts + ctx->info.rate;
	while (*at < size && ctx->ia && (!ctx->whole_file || ctx->cts < stop))
	{
		const int16_t *pcm;
		size_t used;
		int got = ia_decode(ctx->ia, data + *at, size - *at, &used, &pcm);
		*at += used;
		if (got > 0)
		{
			GF_Err e = iamfdec_send(ctx, pcm, got);
			if (e)
				return e;
		}
		else if (got == IA_ERR_NEW && ctx->whole_file)
		{
			GF_Err e = iamfdec_flush(ctx);
			if (!e)
				e = iamfdec_open(ctx, data + *at, (u32)(size - *at), &used);
			if (e)
				return e;
			*at += used;
			stop = ctx->cts + ctx->info.rate;
			if (used)
				continue;
		}
		else if (got < 0 && !ctx->nb_bad++)
			GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[IAMFDec] Damaged data\n"));
		if (!used)
		{
			*at = size;
			break;
		}
	}
	return GF_OK;
}

static GF_Err iamfdec_process(GF_Filter *filter)
{
	GF_IAMFDecCtx *ctx = gf_filter_get_udta(filter);
	GF_FilterPacket *pck;
	const u8 *data;
	u32 size;
	size_t at = 0;
	GF_Err e = GF_OK;

	if (!ctx->ipid)
		return GF_OK;
	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			if (!ctx->whole_file)
				iamfdec_flush(ctx);
			iamfdec_close(ctx);
			ctx->crc = 0;
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}
	data = gf_filter_pck_get_data(pck, &size);
	if (!ctx->whole_file)
	{
		if (data)
			e = iamfdec_decode(ctx, data, size, &at);
		gf_filter_pid_drop_packet(ctx->ipid);
		return e;
	}

	if (!ctx->ia)
	{
		ctx->at = 0;
		e = data && size ? iamfdec_open(ctx, data, size, &ctx->at) : GF_IO_ERR;
	}
	if (!e)
		e = iamfdec_decode(ctx, data, size, &ctx->at);
	if (!e && ctx->at < size)
	{
		/* same packet, next second */
		gf_filter_post_process_task(filter);
		return GF_OK;
	}
	if (!e)
		e = iamfdec_flush(ctx);
	iamfdec_close(ctx);
	gf_filter_pid_drop_packet(ctx->ipid);
	gf_filter_pid_set_eos(ctx->opid);
	return e ? e : GF_EOS;
}

static void iamfdec_finalize(GF_Filter *filter)
{
	iamfdec_close(gf_filter_get_udta(filter));
}

static const char *iamfdec_probe_data(const u8 *data, u32 size, GF_FilterProbeScore *score)
{
	/* the header of a sequence: type 31, no trimming nor extension, 6 bytes, "iamf" */
	if (size >= 8 && (data[0] & 0xFB) == 0xF8 && data[1] == 6 && !memcmp(data + 2, "iamf", 4))
	{
		*score = GF_FPROBE_SUPPORTED;
		return "audio/iamf";
	}
	return NULL;
}

static const GF_FilterCapability IAMFDecCaps[] = {
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_FILE),
	CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_FILE_EXT, "iamf"),
	CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_MIME, "audio/iamf"),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
	{0},
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
	CAP_BOOL(GF_CAPS_INPUT_EXCLUDED, GF_PROP_PID_UNFRAMED, GF_TRUE),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_CODECID_IAMF),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
};

GF_FilterRegister IAMFDecoderRegister = {
	.name = "iamfdec",
	GF_FS_SET_DESCRIPTION("IAMF immersive audio decoder")
	GF_FS_SET_HELP("This filter decodes IAMF (Immersive Audio Model and Formats) from .iamf files and MP4 tracks, with Opus, AAC, FLAC or PCM inside, and renders its loudspeaker beds and sound fields in stereo. The binaural rendering for headphones is not included.")
	.private_size = sizeof(GF_IAMFDecCtx),
	SETCAPS(IAMFDecCaps),
	.configure_pid = iamfdec_configure_pid,
	.process = iamfdec_process,
	.finalize = iamfdec_finalize,
	.probe_data = iamfdec_probe_data,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE iamfdec_register(GF_FilterSession *session)
{
	return &IAMFDecoderRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_iamfdec(void) {
	gf_filter_auto_register("iamfdec", iamfdec_register);
}
