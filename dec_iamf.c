/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / IAMF decoder filter, based on libiamf, of the
 *  Alliance for Open Media.
 *
 *  IAMF describes a mix: beds of loudspeakers, sound fields and voices, coded in
 *  Opus, AAC, FLAC or PCM, with their gains. The library renders the mix for two
 *  loudspeakers, but does not decode: each substream goes out to the decoder of
 *  its codec, which the session finds, and comes back as samples.
 *
 *      file or track -> iamfdec -> stereo
 *                        ^   :
 *      libopus, libfaad  |   :  (coded frames, by memory)
 *      or libflac     <- iamfstreams
 *
 *  A filter cannot be fed by its own outputs, so there are two: iamfdec reads the
 *  stream, and loads iamfstreams, a source without input that sends its coded
 *  frames. The decoders come between them, one for each substream. A frame of
 *  PCM needs nobody and stays here.
 *
 *  The stream comes either bare, a whole .iamf file in one packet, or from an MP4
 *  file, with its descriptors in the configuration of the track. ia_split.c cuts
 *  it, ia_reader.c drives the library; this file only sees GPAC.
 */

#include <emscripten/emscripten.h>
#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>

#include "ia_reader.h"
#include "ia_split.h"

/* on a coded frame, and found again on its samples: its number in the substream, from 1 */
#define PCK_FRAME GF_4CC('I', 'A', 'F', 'R')
/* on the pid of a substream: its place in the list, from 1 */
#define PID_STREAM GF_4CC('I', 'A', 'S', 'T')

/* frames of a substream that may wait for their samples */
#define MAX_WAITING 24

typedef struct
{
	IaStream s;
	GF_FilterPid *coded;     /* output of iamfstreams */
	GF_FilterPid *decoded;   /* input of iamfdec */
	u32 sent;                /* number of the last frame sent */
	u32 seen;                /* number of the last frame that came back */
	Bool used;               /* by the current descriptors */
} Substream;

/* An OBU that waits: its own turn, and its samples if it holds sound. */
typedef struct
{
	u8 *data;                /* as it was, or for sound decoded elsewhere what precedes the sound */
	u32 size;
	u8 header;
	Substream *from;         /* NULL: goes to the library as it is */
	u32 frame;
	u8 *pcm;
	u32 pcm_size;
} Unit;

typedef struct
{
	GF_FilterPid *ipid, *opid;
	GF_Filter *streams_filter;
	IaReader *ia;
	IaInfo info;
	Bool whole_file;
	u32 crc;                 /* of the descriptors of the track */
	u8 *desc;                /* the ones to open */
	u32 desc_size;
	GF_FilterPacket *pck;    /* being read */
	size_t at;               /* in it */
	Bool reopen;             /* another sequence begins at at, or the track changed: once nothing waits */
	Bool input_done, ended;
	GF_List *subs;           /* Substream */
	GF_List *units;          /* Unit */
	u8 *ready;               /* OBUs for the library */
	u32 ready_size, ready_alloc;
	u64 cts;
	u32 nb_bad;
	GF_Err err;
} GF_IAMFDecCtx;

typedef struct
{
	GF_IAMFDecCtx *dec;
} GF_IAMFStreamsCtx;

static void iamfdec_close(GF_IAMFDecCtx *ctx)
{
	ia_close(ctx->ia);
	ctx->ia = NULL;
	ctx->ready_size = 0;
}

static void unit_del(Unit *u)
{
	if (u->data) gf_free(u->data);
	if (u->pcm) gf_free(u->pcm);
	gf_free(u);
}

static void iamfdec_set_format(GF_IAMFDecCtx *ctx, u32 rate)
{
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(rate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(rate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(2));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT, &PROP_LONGUINT(GF_AUDIO_CH_FRONT_LEFT | GF_AUDIO_CH_FRONT_RIGHT));
}

/* ------------------------------------------------------------ what goes out */

/* The substreams of the descriptors: a pid for each one that is new. */
static GF_Err iamfdec_set_streams(GF_IAMFDecCtx *ctx, const u8 *data, u32 size)
{
	IaStream *list;
	Substream *sub;
	u32 i, k;
	int nb = ia_streams(data, size, &list);
	if (nb < 0)
		return GF_OUT_OF_MEM;
	i = 0;
	while ((sub = gf_list_enum(ctx->subs, &i)))
		sub->used = GF_FALSE;
	for (k = 0; k < (u32)nb; k++)
	{
		IaStream *s = &list[k];
		i = 0;
		while ((sub = gf_list_enum(ctx->subs, &i)))
		{
			if (!sub->used && sub->s.id == s->id && sub->s.codec == s->codec && sub->s.channels == s->channels && sub->s.frame == s->frame
				&& sub->s.config_size == s->config_size && (!s->config_size || !memcmp(sub->s.config, s->config, s->config_size)))
				break;
		}
		if (!sub)
		{
			GF_FilterPid *pid;
			GF_SAFEALLOC(sub, Substream);
			if (!sub)
				break;
			sub->s = *s;
			s->config = NULL; /* now ours */
			gf_list_add(ctx->subs, sub);
			sub->coded = pid = gf_filter_pid_new(ctx->streams_filter);
			gf_filter_pid_set_property(pid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_AUDIO));
			gf_filter_pid_set_property(pid, GF_PROP_PID_CODECID, &PROP_UINT(sub->s.codec == IA_CODEC_OPUS ? GF_CODECID_OPUS : sub->s.codec == IA_CODEC_AAC ? GF_CODECID_AAC_MPEG4 : GF_CODECID_FLAC));
			gf_filter_pid_set_property(pid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(sub->s.rate));
			gf_filter_pid_set_property(pid, GF_PROP_PID_TIMESCALE, &PROP_UINT(sub->s.rate));
			gf_filter_pid_set_property(pid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(sub->s.channels));
			gf_filter_pid_set_property(pid, GF_PROP_PID_CHANNEL_LAYOUT, &PROP_LONGUINT(sub->s.channels == 1 ? GF_AUDIO_CH_FRONT_CENTER : GF_AUDIO_CH_FRONT_LEFT | GF_AUDIO_CH_FRONT_RIGHT));
			gf_filter_pid_set_property(pid, GF_PROP_PID_SAMPLES_PER_FRAME, &PROP_UINT(sub->s.frame));
			gf_filter_pid_set_property(pid, GF_PROP_PID_ID, &PROP_UINT(gf_list_count(ctx->subs)));
			gf_filter_pid_set_property(pid, PID_STREAM, &PROP_UINT(gf_list_count(ctx->subs)));
			if (sub->s.codec == IA_CODEC_AAC)
				gf_filter_pid_set_property(pid, GF_PROP_PID_DECODER_CONFIG, &PROP_DATA(sub->s.config, sub->s.config_size));
		}
		sub->used = GF_TRUE;
	}
	ia_streams_free(list, nb);
	return k == (u32)nb ? GF_OK : GF_OUT_OF_MEM;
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
	return iamfdec_set_streams(ctx, data, (u32)*used);
}

static Substream *sub_of(GF_IAMFDecCtx *ctx, u32 id)
{
	Substream *sub;
	u32 i = 0;
	while ((sub = gf_list_enum(ctx->subs, &i)))
		if (sub->used && sub->s.id == id)
			return sub;
	return NULL;
}

static GF_Err send_coded(Substream *sub, const u8 *data, u32 size)
{
	GF_Err e;
	u8 *out;
	/* libflac reads files: each frame goes out as one */
	u32 before = sub->s.codec == IA_CODEC_FLAC ? sub->s.config_size : 0;
	GF_FilterPacket *dst = gf_filter_pck_new_alloc(sub->coded, before + size, &out);
	if (!dst)
		return GF_OUT_OF_MEM;
	if (before)
		memcpy(out, sub->s.config, before);
	memcpy(out + before, data, size);
	gf_filter_pck_set_cts(dst, (u64)sub->sent * sub->s.frame);
	gf_filter_pck_set_duration(dst, sub->s.frame);
	gf_filter_pck_set_sap(dst, GF_FILTER_SAP_1);
	gf_filter_pck_set_property(dst, PCK_FRAME, &PROP_UINT(++sub->sent));
	/* pending: the decoder is not there yet, the session keeps the packet */
	e = gf_filter_pck_send(dst);
	return e == GF_PENDING_PACKET ? GF_OK : e;
}

/* Cuts what was read into units, until enough of them wait. */
static GF_Err iamfdec_split(GF_IAMFDecCtx *ctx)
{
	u32 size = 0, max = MAX_WAITING * (gf_list_count(ctx->subs) + 2);
	const u8 *data = ctx->pck ? gf_filter_pck_get_data(ctx->pck, &size) : NULL;

	if (ctx->reopen)
	{
		GF_Err e;
		size_t used = 0;
		/* iamfdec first takes what the library still holds, and closes it */
		if (gf_list_count(ctx->units) || ctx->ia)
			return GF_OK;
		if (ctx->desc)
		{
			e = iamfdec_open(ctx, ctx->desc, ctx->desc_size, &used);
			gf_free(ctx->desc);
			ctx->desc = NULL;
		}
		else
		{
			if (!data)
				return GF_OK;
			e = iamfdec_open(ctx, data + ctx->at, size - (u32)ctx->at, &used);
			ctx->at += used;
			if (!e && !used)
				e = GF_NON_COMPLIANT_BITSTREAM;
		}
		if (e)
			return e;
		ctx->reopen = GF_FALSE;
	}

	while (data && ctx->at < size && gf_list_count(ctx->units) < max)
	{
		IaObu o;
		Unit *u;
		const u8 *d = data + ctx->at;
		if (!ia_obu(d, size - ctx->at, &o))
		{
			if (!ctx->nb_bad++)
				GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[IAMFDec] Damaged data\n"));
			ctx->at = size;
			break;
		}
		if (o.type == IA_OBU_SEQUENCE && !o.redundant && ctx->whole_file)
		{
			/* what waits belongs to the sequence that ends */
			ctx->reopen = GF_TRUE;
			break;
		}
		GF_SAFEALLOC(u, Unit);
		if (!u)
			return GF_OUT_OF_MEM;
		gf_list_add(ctx->units, u);
		if (o.audio)
			u->from = sub_of(ctx, o.substream);
		if (u->from)
		{
			GF_Err e = send_coded(u->from, d + o.payload, (u32)(o.size - o.payload));
			if (e)
				return e;
			u->frame = u->from->sent;
			u->header = d[0];
			d += o.body;
			u->size = (u32)(o.payload - o.body);
		}
		else
			u->size = (u32)o.size;
		u->data = gf_malloc(u->size + 1);
		if (!u->data)
			return GF_OUT_OF_MEM;
		memcpy(u->data, d, u->size);
		ctx->at += o.size;
	}
	if (ctx->pck && ctx->at >= size)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		ctx->pck = NULL;
		if (ctx->whole_file)
			ctx->input_done = GF_TRUE;
	}
	return GF_OK;
}

static GF_Err iamfstreams_process(GF_Filter *filter)
{
	Substream *sub;
	u32 i = 0;
	GF_IAMFDecCtx *dec = ((GF_IAMFStreamsCtx *)gf_filter_get_udta(filter))->dec;
	if (!dec || dec->ended)
		return GF_EOS;
	if (!dec->err)
		dec->err = iamfdec_split(dec);
	/* the library may have something to do, or an error to tell */
	if (dec->pck || dec->input_done || dec->err || gf_list_count(dec->units))
		gf_filter_post_process_task((GF_Filter *)gf_filter_pid_get_udta(dec->opid));
	if (dec->err || (dec->input_done && !dec->reopen))
	{
		while ((sub = gf_list_enum(dec->subs, &i)))
			gf_filter_pid_set_eos(sub->coded);
		return GF_EOS;
	}
	/* called again by iamfdec */
	return GF_EOS;
}

static void iamfstreams_finalize(GF_Filter *filter)
{
	GF_IAMFDecCtx *dec = ((GF_IAMFStreamsCtx *)gf_filter_get_udta(filter))->dec;
	if (dec)
		dec->streams_filter = NULL;
}

/* ---------------------------------------------------------- what comes back */

static Unit *unit_of(GF_IAMFDecCtx *ctx, const Substream *sub, u32 frame)
{
	Unit *u;
	u32 i = 0;
	while ((u = gf_list_enum(ctx->units, &i)))
		if (u->from == sub && u->frame == frame)
			return u;
	return NULL;
}

static GF_Err take_decoded(GF_IAMFDecCtx *ctx)
{
	Substream *sub;
	u32 i = 0;
	while ((sub = gf_list_enum(ctx->subs, &i)))
	{
		GF_FilterPacket *pck;
		if (!sub->decoded)
			continue;
		while ((pck = gf_filter_pid_get_packet(sub->decoded)))
		{
			u32 size, channels;
			const u8 *data = gf_filter_pck_get_data(pck, &size);
			const GF_PropertyValue *p = gf_filter_pck_get_property(pck, PCK_FRAME);
			Unit *u = p && p->value.uint > sub->seen ? unit_of(ctx, sub, p->value.uint) : NULL;
			if (u && data)
			{
				sub->seen = p->value.uint;
				p = gf_filter_pid_get_property(sub->decoded, GF_PROP_PID_NUM_CHANNELS);
				channels = p ? p->value.uint : sub->s.channels;
				if (channels == sub->s.channels)
				{
					u->pcm = gf_malloc(size + 1);
					if (u->pcm)
						memcpy(u->pcm, data, u->pcm_size = size);
				}
				else if (channels)
				{
					/* a decoder that made two channels of one, or the reverse */
					u32 s, c, n = size / (2 * channels);
					const s16 *in = (const s16 *)data;
					u->pcm = gf_malloc(n * 2 * sub->s.channels + 1);
					if (u->pcm)
					{
						for (s = 0; s < n; s++)
							for (c = 0; c < sub->s.channels; c++)
								((s16 *)u->pcm)[s * sub->s.channels + c] = in[s * channels + (c < channels ? c : 0)];
						u->pcm_size = n * 2 * sub->s.channels;
					}
				}
				if (!u->pcm)
				{
					gf_filter_pid_drop_packet(sub->decoded);
					return GF_OUT_OF_MEM;
				}
			}
			gf_filter_pid_drop_packet(sub->decoded);
		}
		if (gf_filter_pid_is_eos(sub->decoded))
			sub->seen = 0xFFFFFFFF;
	}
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

/* Hands to the library the units that need nothing more, in their order. */
static GF_Err iamfdec_render(GF_IAMFDecCtx *ctx)
{
	Unit *u;
	u32 at = 0;
	while ((u = gf_list_get(ctx->units, 0)))
	{
		/* a later frame came back: this one never will, and the library puts silence */
		if (u->from && !u->pcm && u->from->seen <= u->frame)
			break;
		if (ctx->ready_size + u->size + u->pcm_size + 8 > ctx->ready_alloc)
		{
			u32 n = (ctx->ready_size + u->size + u->pcm_size + 8) * 2;
			u8 *grown = gf_realloc(ctx->ready, n);
			if (!grown)
				return GF_OUT_OF_MEM;
			ctx->ready = grown;
			ctx->ready_alloc = n;
		}
		if (u->from)
			ctx->ready_size += (u32)ia_obu_write(ctx->ready + ctx->ready_size, u->header, u->data, u->size, u->pcm, u->pcm_size);
		else
		{
			memcpy(ctx->ready + ctx->ready_size, u->data, u->size);
			ctx->ready_size += u->size;
		}
		gf_list_rem(ctx->units, 0);
		unit_del(u);
	}
	while (at < ctx->ready_size && ctx->ia)
	{
		const int16_t *pcm;
		size_t used;
		int got = ia_decode(ctx->ia, ctx->ready + at, ctx->ready_size - at, &used, &pcm);
		at += (u32)used;
		if (got > 0)
		{
			GF_Err e = iamfdec_send(ctx, pcm, got);
			if (e)
				return e;
		}
		else if (got < 0 && !ctx->nb_bad++)
			GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[IAMFDec] Damaged data\n"));
		if (!used)
		{
			/* got > 0: the library still holds sound; else it lacks data */
			if (got > 0)
				continue;
			if (got < 0)
				at = ctx->ready_size;
			break;
		}
	}
	if (at)
	{
		ctx->ready_size -= at;
		memmove(ctx->ready, ctx->ready + at, ctx->ready_size);
	}
	return GF_OK;
}

/* ------------------------------------------------------------------ filters */

static GF_Err iamfdec_load_streams(GF_Filter *filter, GF_IAMFDecCtx *ctx)
{
	GF_Err e = GF_OK;
	if (ctx->streams_filter)
		return GF_OK;
	/* RSID: its pids only go to a filter that asks for them, this one */
	ctx->streams_filter = gf_filter_connect_source(filter, "iamfstreams:RSID", NULL, GF_FALSE, &e);
	if (!ctx->streams_filter)
		return e ? e : GF_FILTER_NOT_FOUND;
	((GF_IAMFStreamsCtx *)gf_filter_get_udta(ctx->streams_filter))->dec = ctx;
	return gf_filter_set_source(filter, ctx->streams_filter, NULL);
}

static GF_Err iamfdec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	GF_IAMFDecCtx *ctx = gf_filter_get_udta(filter);
	const GF_PropertyValue *p;
	Substream *sub;
	GF_Err e;
	u32 i = 0;

	if (is_remove)
	{
		while ((sub = gf_list_enum(ctx->subs, &i)))
		{
			if (sub->decoded == pid)
			{
				sub->decoded = NULL;
				sub->seen = 0xFFFFFFFF;
				return GF_OK;
			}
		}
		if (pid != ctx->ipid)
			return GF_OK;
		iamfdec_close(ctx);
		ctx->ended = GF_TRUE;
		if (ctx->opid)
			gf_filter_pid_remove(ctx->opid);
		ctx->opid = NULL;
		ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;

	/* the samples of a substream */
	p = gf_filter_pid_get_property(pid, PID_STREAM);
	if (p)
	{
		sub = p->value.uint ? gf_list_get(ctx->subs, p->value.uint - 1) : NULL;
		if (!sub)
			return GF_NOT_SUPPORTED;
		sub->decoded = pid;
		gf_filter_pid_set_framing_mode(pid, GF_TRUE);
		return GF_OK;
	}
	if (ctx->ipid && ctx->ipid != pid)
		return GF_REQUIRES_NEW_INSTANCE;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_CODECID);
	if (p && p->value.uint == GF_CODECID_RAW)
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
		gf_filter_pid_set_udta(ctx->opid, filter);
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
	iamfdec_set_format(ctx, ctx->info.rate ? ctx->info.rate : 48000);

	e = iamfdec_load_streams(filter, ctx);
	if (e)
		return e;
	if (ctx->whole_file)
	{
		ctx->reopen = GF_TRUE;
		return GF_OK;
	}
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_DECODER_CONFIG);
	if (p && p->value.data.ptr)
	{
		/* a version, the size of the descriptors in groups of 7 bits, and them */
		const u8 *d = p->value.data.ptr;
		u32 size = p->value.data.size, i = 1;
		u32 crc = gf_crc_32(d, size);
		if (crc == ctx->crc)
			return GF_OK;
		while (i < size && (d[i] & 0x80))
			i++;
		i++;
		if (i >= size)
			return GF_NOT_SUPPORTED;
		if (ctx->desc)
			gf_free(ctx->desc);
		ctx->desc_size = size - i;
		ctx->desc = gf_malloc(ctx->desc_size);
		if (!ctx->desc)
			return GF_OUT_OF_MEM;
		memcpy(ctx->desc, d + i, ctx->desc_size);
		ctx->crc = crc;
		ctx->reopen = GF_TRUE;
	}
	return GF_OK;
}

static GF_Err iamfdec_process(GF_Filter *filter)
{
	GF_IAMFDecCtx *ctx = gf_filter_get_udta(filter);
	GF_Err e;

	if (!ctx->ipid)
		return GF_OK;
	if (ctx->ended)
		return GF_EOS;
	e = take_decoded(ctx);
	if (!e)
		e = iamfdec_render(ctx);
	if (!e)
		e = ctx->err;
	if (e)
	{
		ctx->err = e;
		if (ctx->pck || gf_filter_pid_get_packet(ctx->ipid))
			gf_filter_pid_drop_packet(ctx->ipid);
		ctx->pck = NULL;
		ctx->ended = GF_TRUE;
		if (ctx->streams_filter)
			gf_filter_post_process_task(ctx->streams_filter);
		gf_filter_pid_set_eos(ctx->opid);
		return e;
	}
	/* a sequence is over: what the decoder and the limiter still hold */
	if (ctx->reopen && ctx->ia && !gf_list_count(ctx->units))
	{
		e = iamfdec_flush(ctx);
		iamfdec_close(ctx);
		if (e)
			return e;
	}

	if (!ctx->pck && !ctx->input_done)
	{
		ctx->pck = gf_filter_pid_get_packet(ctx->ipid);
		ctx->at = 0;
		if (!ctx->pck && gf_filter_pid_is_eos(ctx->ipid))
			ctx->input_done = GF_TRUE;
	}
	if (ctx->input_done && !ctx->pck && !gf_list_count(ctx->units))
	{
		e = iamfdec_flush(ctx);
		iamfdec_close(ctx);
		ctx->ended = GF_TRUE;
		gf_filter_post_process_task(ctx->streams_filter);
		gf_filter_pid_set_eos(ctx->opid);
		return e ? e : GF_EOS;
	}
	if (ctx->pck || ctx->input_done)
		gf_filter_post_process_task(ctx->streams_filter);
	return GF_OK;
}

static GF_Err iamfdec_initialize(GF_Filter *filter)
{
	GF_IAMFDecCtx *ctx = gf_filter_get_udta(filter);
	ctx->subs = gf_list_new();
	ctx->units = gf_list_new();
	/* the file or the track, and the substreams once decoded */
	gf_filter_set_max_extra_input_pids(filter, 255);
	return ctx->subs && ctx->units ? GF_OK : GF_OUT_OF_MEM;
}

static void iamfdec_finalize(GF_Filter *filter)
{
	GF_IAMFDecCtx *ctx = gf_filter_get_udta(filter);
	Substream *sub;
	Unit *u;
	if (ctx->streams_filter)
		((GF_IAMFStreamsCtx *)gf_filter_get_udta(ctx->streams_filter))->dec = NULL;
	iamfdec_close(ctx);
	while ((u = gf_list_pop_back(ctx->units)))
		unit_del(u);
	gf_list_del(ctx->units);
	while ((sub = gf_list_pop_back(ctx->subs)))
	{
		free(sub->s.config);
		gf_free(sub);
	}
	gf_list_del(ctx->subs);
	if (ctx->ready) gf_free(ctx->ready);
	if (ctx->desc) gf_free(ctx->desc);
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
	{0},
	/* the decoded substreams: only once the filter is there, so that no other
	 * sound is ever sent through it */
	CAP_UINT(GF_CAPS_INPUT_LOADED_FILTER, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
	CAP_UINT(GF_CAPS_INPUT_LOADED_FILTER, GF_PROP_PID_CODECID, GF_CODECID_RAW),
	CAP_UINT(GF_CAPS_INPUT_LOADED_FILTER, GF_PROP_PID_AUDIO_FORMAT, GF_AUDIO_FMT_S16),
};

static const GF_FilterCapability IAMFStreamsCaps[] = {
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_OPUS),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_AAC_MPEG4),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_FLAC),
};

GF_FilterRegister IAMFStreamsRegister = {
	.name = "iamfstreams",
	GF_FS_SET_DESCRIPTION("IAMF substreams")
	GF_FS_SET_HELP("This filter is loaded by iamfdec, and sends the substreams of an IAMF stream to the decoders of their codecs.")
	.flags = GF_FS_REG_EXPLICIT_ONLY,
	.private_size = sizeof(GF_IAMFStreamsCtx),
	SETCAPS(IAMFStreamsCaps),
	.process = iamfstreams_process,
	.finalize = iamfstreams_finalize,
};

GF_FilterRegister IAMFDecoderRegister = {
	.name = "iamfdec",
	GF_FS_SET_DESCRIPTION("IAMF immersive audio decoder")
	GF_FS_SET_HELP("This filter decodes IAMF (Immersive Audio Model and Formats) from .iamf files and MP4 tracks, and renders its loudspeaker beds and sound fields in stereo. The binaural rendering for headphones is not included.")
	.private_size = sizeof(GF_IAMFDecCtx),
	SETCAPS(IAMFDecCaps),
	.configure_pid = iamfdec_configure_pid,
	.process = iamfdec_process,
	.initialize = iamfdec_initialize,
	.finalize = iamfdec_finalize,
	.probe_data = iamfdec_probe_data,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE iamfdec_register(GF_FilterSession *session)
{
	return &IAMFDecoderRegister;
}

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE iamfstreams_register(GF_FilterSession *session)
{
	return &IAMFStreamsRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_iamfdec(void) {
	gf_filter_auto_register("iamfdec", iamfdec_register);
	gf_filter_auto_register("iamfstreams", iamfstreams_register);
}
