#include "ia_reader.h"
#include <stdlib.h>
#include "IAMF_decoder.h"

struct IaReader
{
	IAMF_DecoderHandle dec;
	int16_t *pcm;
	IaInfo info;
};

static int configure(IaReader *ia, const uint8_t *data, size_t size, size_t *used, long long mix, int speakers, unsigned rate)
{
	uint32_t n = 0;
	int err;
	ia->dec = IAMF_decoder_open();
	if (!ia->dec)
		return IAMF_ERR_ALLOC_FAIL;
	IAMF_decoder_set_bit_depth(ia->dec, 16);
	if (rate)
		IAMF_decoder_set_sampling_rate(ia->dec, rate);
	IAMF_decoder_output_layout_set_sound_system(ia->dec, (IAMF_SoundSystem)speakers);
	if (mix >= 0)
		IAMF_decoder_set_mix_presentation_id(ia->dec, (uint64_t)mix);
	err = IAMF_decoder_configure(ia->dec, data, (uint32_t)size, &n);
	*used = n;
	/* the descriptors alone: nothing tells the library that they are complete */
	if (err == IAMF_ERR_BUFFER_TOO_SMALL && n == size)
	{
		IAMF_decoder_close(ia->dec);
		ia->dec = IAMF_decoder_open();
		if (!ia->dec)
			return IAMF_ERR_ALLOC_FAIL;
		IAMF_decoder_set_bit_depth(ia->dec, 16);
		if (rate)
			IAMF_decoder_set_sampling_rate(ia->dec, rate);
		IAMF_decoder_output_layout_set_sound_system(ia->dec, (IAMF_SoundSystem)speakers);
		if (mix >= 0)
			IAMF_decoder_set_mix_presentation_id(ia->dec, (uint64_t)mix);
		err = IAMF_decoder_configure(ia->dec, data, (uint32_t)size, NULL);
	}
	return err;
}

static const char *codec_name(IAMF_CodecID id)
{
	switch (id)
	{
	case IAMF_CODEC_OPUS: return "Opus";
	case IAMF_CODEC_AAC: return "AAC";
	case IAMF_CODEC_FLAC: return "FLAC";
	case IAMF_CODEC_PCM: return "PCM";
	default: return "unknown";
	}
}

IaReader *ia_open(const uint8_t *data, size_t size, size_t *used, long long mix, int speakers, int *err)
{
	IaReader *ia = calloc(1, sizeof(*ia));
	IAMF_StreamInfo *s = NULL;
	unsigned rate = 0, pass, i;
	*used = 0;
	*err = IA_ERR_MEMORY;
	if (!ia)
		return NULL;
	if (!data || !size || size > INT32_MAX)
	{
		*err = IA_ERR_DATA;
		goto fail;
	}
	/* The library gives 48 kHz unless told otherwise, and the rate is known once
	 * the descriptors are read: a second time for the other rates. */
	for (pass = 0; pass < 2; pass++)
	{
		int e = configure(ia, data, size, used, mix, speakers, rate);
		if (e != IAMF_OK)
		{
			*err = e == IAMF_ERR_ALLOC_FAIL ? IA_ERR_MEMORY : IA_ERR_DATA;
			goto fail;
		}
		s = IAMF_decoder_get_stream_info(ia->dec);
		if (!s)
			goto fail;
		if (rate || s->iamf_stream_info.sampling_rate == 48000 || !s->iamf_stream_info.sampling_rate)
			break;
		rate = s->iamf_stream_info.sampling_rate;
		IAMF_decoder_free_stream_info(s);
		s = NULL;
		IAMF_decoder_close(ia->dec);
		ia->dec = NULL;
	}
	ia->info.rate = rate ? rate : 48000;
	ia->info.channels = (unsigned)IAMF_layout_sound_system_channels_count((IAMF_SoundSystem)speakers);
	ia->info.frame = s->max_frame_size;
	ia->info.elements = s->iamf_stream_info.audio_element_count;
	ia->info.codec = "unknown";
	for (i = 0; i < ia->info.elements && s->iamf_stream_info.audio_elements; i++)
	{
		const iamf_audio_element_info_t *a = &s->iamf_stream_info.audio_elements[i];
		if (!i)
			ia->info.codec = codec_name(a->codec_id);
		ia->info.ambisonics |= a->element_type == AUDIO_ELEMENT_SCENE_BASED;
	}
	IAMF_decoder_free_stream_info(s);
	ia->pcm = calloc((size_t)ia->info.frame * ia->info.channels, sizeof(int16_t));
	if (!ia->pcm)
		goto fail;
	*err = 0;
	return ia;
fail:
	ia_close(ia);
	return NULL;
}

void ia_info(const IaReader *ia, IaInfo *info)
{
	*info = ia->info;
}

int ia_decode(IaReader *ia, const uint8_t *data, size_t size, size_t *used, const int16_t **pcm)
{
	uint32_t n = 0;
	int got;
	*pcm = ia->pcm;
	*used = size;
	if (size > INT32_MAX)
		return IA_ERR_DATA;
	got = IAMF_decoder_decode(ia->dec, size ? data : NULL, (int32_t)size, &n, ia->pcm);
	if (size)
		*used = n;
	if (got == IAMF_ERR_INVALID_STATE)
		return IA_ERR_NEW;
	return got < 0 ? IA_ERR_DATA : got;
}

void ia_close(IaReader *ia)
{
	if (!ia)
		return;
	if (ia->dec)
		IAMF_decoder_close(ia->dec);
	free(ia->pcm);
	free(ia);
}
