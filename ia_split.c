#include "ia_split.h"
#include <stdlib.h>
#include <string.h>

typedef struct
{
	const uint8_t *data;
	size_t size, at;
	int bad;
} Reader;

static unsigned int byte(Reader *r)
{
	if (r->at >= r->size)
	{
		r->bad = 1;
		return 0;
	}
	return r->data[r->at++];
}

static uint32_t leb(Reader *r)
{
	uint64_t v = 0;
	unsigned int i, b;
	for (i = 0; i < 8; i++)
	{
		b = byte(r);
		v |= (uint64_t)(b & 0x7F) << (7 * i);
		if (!(b & 0x80))
			break;
	}
	if (i == 8 || v > 0xFFFFFFFFu)
		r->bad = 1;
	return (uint32_t)v;
}

static void skip(Reader *r, size_t n)
{
	if (n > r->size - r->at)
	{
		r->bad = 1;
		r->at = r->size;
	}
	else
		r->at += n;
}

int ia_obu(const uint8_t *data, size_t size, IaObu *obu)
{
	Reader r = {data, size, 0, 0};
	unsigned int b = byte(&r);
	uint32_t n = leb(&r);
	memset(obu, 0, sizeof(*obu));
	if (r.bad || n > size - r.at)
		return 0;
	obu->type = b >> 3;
	obu->redundant = (b >> 2) & 1;
	obu->audio = obu->type >= IA_OBU_AUDIO && obu->type <= 23;
	obu->body = r.at;
	obu->size = r.size = r.at + n;
	if (obu->audio && (b & 2))
	{
		leb(&r);
		leb(&r);
	}
	if (b & 1)
		skip(&r, leb(&r));
	if (obu->audio)
		obu->substream = obu->type == IA_OBU_AUDIO ? leb(&r) : obu->type - IA_OBU_AUDIO - 1;
	obu->payload = r.at;
	/* damaged inside: the library decides what to do with it */
	if (r.bad)
		obu->audio = 0;
	return 1;
}

typedef struct
{
	uint32_t id;
	IaCodec codec;
	unsigned int rate, frame;
	const uint8_t *config;
	uint32_t config_size;
} Codec;

static const unsigned int aac_rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};

/* An MPEG-4 descriptor: tag, size. */
static uint32_t descriptor(Reader *r, unsigned int tag)
{
	uint32_t n = 0;
	unsigned int b, i = 0;
	if (byte(r) != tag)
		r->bad = 1;
	do
	{
		b = byte(r);
		n = n << 7 | (b & 0x7F);
	} while ((b & 0x80) && ++i < 4);
	return n;
}

static void read_codec(const uint8_t *data, size_t size, Codec *c)
{
	Reader r = {data, size, 0, 0};
	const uint8_t *name;
	unsigned int b;
	memset(c, 0, sizeof(*c));
	c->id = leb(&r);
	name = data + r.at;
	skip(&r, 4);
	c->frame = leb(&r);
	skip(&r, 2);
	if (r.bad || c->frame > 192000)
		return;
	c->config = data + r.at;
	c->config_size = (uint32_t)(size - r.at);
	if (!memcmp(name, "Opus", 4))
	{
		c->codec = IA_CODEC_OPUS;
		c->rate = 48000;
	}
	else if (!memcmp(name, "mp4a", 4))
	{
		descriptor(&r, 4);
		skip(&r, 13);
		c->config_size = descriptor(&r, 5);
		if (r.bad || c->config_size < 2 || c->config_size > r.size - r.at)
			return;
		c->config = data + r.at;
		b = (c->config[0] & 7) << 1 | c->config[1] >> 7;
		if (b < 13)
			c->rate = aac_rates[b];
		else if (b == 15 && c->config_size >= 5)
			c->rate = (unsigned int)(c->config[1] & 0x7F) << 17 | c->config[2] << 9 | c->config[3] << 1 | c->config[4] >> 7;
		else
			return;
		c->codec = IA_CODEC_AAC;
	}
	else if (!memcmp(name, "fLaC", 4))
	{
		/* metadata blocks, STREAMINFO first */
		if (c->config_size < 38 || (c->config[0] & 0x7F) || c->config[1] || c->config[2] || c->config[3] != 34)
			return;
		c->config += 4;
		c->config_size = 34;
		c->rate = c->config[10] << 12 | c->config[11] << 4 | c->config[12] >> 4;
		c->codec = IA_CODEC_FLAC;
	}
}

/* The configuration of one substream: the one of the codec, with its channels. */
static int set_config(IaStream *s, const Codec *c)
{
	uint8_t *d;
	if (c->codec == IA_CODEC_AAC)
	{
		unsigned int at = ((c->config[0] & 7) << 1 | c->config[1] >> 7) == 15 ? 4 : 1;
		d = malloc(c->config_size);
		if (!d)
			return -1;
		memcpy(d, c->config, c->config_size);
		d[at] = (uint8_t)((d[at] & 0x87) | s->channels << 3);
		s->config = d;
		s->config_size = c->config_size;
	}
	else if (c->codec == IA_CODEC_FLAC)
	{
		d = malloc(42);
		if (!d)
			return -1;
		memcpy(d, "fLaC\x80\0\0\x22", 8);
		memcpy(d + 8, c->config, 34);
		d[20] = (uint8_t)((d[20] & 0xF1) | (s->channels - 1) << 1);
		d[21] &= 0xF0;
		d[22] = (uint8_t)(c->frame >> 24);
		d[23] = (uint8_t)(c->frame >> 16);
		d[24] = (uint8_t)(c->frame >> 8);
		d[25] = (uint8_t)c->frame;
		memset(d + 26, 0, 16); /* no checksum */
		s->config = d;
		s->config_size = 42;
	}
	return 0;
}

/* What a parameter of the element is, up to where the next one begins. */
static void skip_parameter(Reader *r)
{
	uint32_t type = leb(r), i, n;
	if (type != 1 && type != 2)
	{
		skip(r, leb(r));
		return;
	}
	leb(r);
	leb(r);
	if (!(byte(r) & 0x80))
	{
		leb(r);
		if (!leb(r))
		{
			n = leb(r);
			for (i = 0; i < n && !r->bad; i++)
				leb(r);
		}
	}
	if (type == 1)
		skip(r, 2);
}

/* Adds to the list the substreams of an element. */
static int read_element(const uint8_t *data, size_t size, const Codec *codecs, int nb_codecs, IaStream **list, int nb)
{
	Reader r = {data, size, 0, 0};
	unsigned int type, layers, i, j, count, coupled, b;
	uint32_t codec_id, n, k;
	const Codec *c = NULL;
	int first = nb;
	IaStream *grown;

	leb(&r);
	type = byte(&r) >> 5;
	codec_id = leb(&r);
	n = leb(&r);
	for (i = 0; i < (unsigned int)nb_codecs; i++)
		if (codecs[i].id == codec_id)
			c = &codecs[i];
	if (r.bad || !c || !c->codec || !n || n > size)
		return nb;
	grown = realloc(*list, (nb + n) * sizeof(IaStream));
	if (!grown)
		return -1;
	*list = grown;
	memset(grown + nb, 0, n * sizeof(IaStream));
	for (k = 0; k < n; k++)
	{
		grown[nb + k].id = leb(&r);
		grown[nb + k].codec = c->codec;
		grown[nb + k].channels = 1;
		grown[nb + k].rate = c->rate;
		grown[nb + k].frame = c->frame;
	}
	k = leb(&r);
	while (k-- && !r.bad)
		skip_parameter(&r);
	/* which ones carry two channels: in each layer, the first ones */
	if (type == 0)
	{
		layers = byte(&r) >> 5;
		for (i = 0, j = 0; i < layers && !r.bad; i++)
		{
			b = byte(&r);
			count = byte(&r);
			coupled = byte(&r);
			if (b & 8)
				skip(&r, 3);
			if (!i && (b >> 4) == 15)
				skip(&r, 1);
			for (k = 0; k < count && j < n; k++, j++)
				if (k < coupled)
					grown[nb + j].channels = 2;
		}
	}
	else if (type == 1 && leb(&r) == 1)
	{
		skip(&r, 2);
		coupled = byte(&r);
		for (k = 0; k < coupled && k < n; k++)
			grown[nb + k].channels = 2;
	}
	if (r.bad)
		return nb;
	for (i = 0; i < n; i++)
	{
		if (set_config(&grown[first + i], c))
			return -1 - (nb + (int)n);
	}
	return nb + (int)n;
}

int ia_streams(const uint8_t *data, size_t size, IaStream **list)
{
	Codec codecs[8];
	int nb_codecs = 0, nb = 0, pass, got;
	*list = NULL;
	/* an element may come before its codec */
	for (pass = 0; pass < 2; pass++)
	{
		size_t at = 0;
		IaObu o;
		while (at < size && ia_obu(data + at, size - at, &o))
		{
			const uint8_t *d = data + at + o.payload;
			size_t n = o.size - o.payload;
			at += o.size;
			if (o.redundant)
				continue;
			if (!pass && o.type == IA_OBU_CODEC && nb_codecs < 8)
				read_codec(d, n, &codecs[nb_codecs++]);
			else if (pass && o.type == IA_OBU_ELEMENT)
			{
				got = read_element(d, n, codecs, nb_codecs, list, nb);
				if (got < 0)
				{
					ia_streams_free(*list, got == -1 ? nb : -1 - got);
					*list = NULL;
					return -1;
				}
				nb = got;
			}
		}
	}
	return nb;
}

void ia_streams_free(IaStream *list, int nb)
{
	int i;
	for (i = 0; i < nb; i++)
		free(list[i].config);
	free(list);
}

size_t ia_obu_write(uint8_t *out, uint8_t header, const uint8_t *pre, size_t pre_size, const void *sound, size_t sound_size)
{
	size_t at = 0, n = pre_size + sound_size;
	out[at++] = header;
	do
	{
		out[at++] = (uint8_t)((n & 0x7F) | (n > 0x7F ? 0x80 : 0));
		n >>= 7;
	} while (n);
	memcpy(out + at, pre, pre_size);
	at += pre_size;
	if (sound_size)
		memcpy(out + at, sound, sound_size);
	return at + sound_size;
}
