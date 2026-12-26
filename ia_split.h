/*
 *  Cuts an IAMF stream into its OBUs, and finds in the descriptors how each
 *  substream is coded: what is needed to have the substreams decoded elsewhere.
 *  Neither the library nor GPAC appears here.
 */
#ifndef IA_SPLIT_H
#define IA_SPLIT_H

#include <stddef.h>
#include <stdint.h>

enum
{
	IA_OBU_CODEC = 0,
	IA_OBU_ELEMENT = 1,
	IA_OBU_AUDIO = 5,       /* 5 to 23, see IaObu.audio */
	IA_OBU_SEQUENCE = 31
};

typedef struct
{
	unsigned int type;
	int redundant;          /* a copy of a descriptor already given */
	int audio;              /* coded sound of a substream */
	uint32_t substream;     /* its identifier */
	size_t size;            /* of the whole OBU */
	size_t body;            /* offset of what follows the size: trimming, extension, identifier */
	size_t payload;         /* offset of the coded sound, or of the content */
} IaObu;

typedef enum
{
	IA_CODEC_NONE = 0,      /* PCM, or unknown: the library reads it by itself */
	IA_CODEC_OPUS,
	IA_CODEC_AAC,
	IA_CODEC_FLAC
} IaCodec;

typedef struct
{
	uint32_t id;
	IaCodec codec;
	unsigned int channels;  /* 1 or 2 */
	unsigned int rate, frame;
	uint8_t *config;        /* AAC: AudioSpecificConfig; FLAC: a header for each frame, see ia_streams */
	uint32_t config_size;
} IaStream;

/* 1 and the OBU at data, 0 if there is not one whole OBU. */
int ia_obu(const uint8_t *data, size_t size, IaObu *obu);

/* Reads the descriptors: the substreams to decode elsewhere, in *list (to be
 * freed with ia_streams_free). A FLAC configuration is a whole beginning of
 * file, "fLaC" and STREAMINFO, that says one frame long: with a frame behind it,
 * it makes a FLAC file. Returns their number, or -1 if memory lacks. */
int ia_streams(const uint8_t *data, size_t size, IaStream **list);
void ia_streams_free(IaStream *list, int nb);

/* Writes an OBU of a substream again with other sound inside: header (its first
 * byte), pre (what is between the size and the sound). out: 6 + pre_size +
 * sound_size bytes at least. Returns its size. */
size_t ia_obu_write(uint8_t *out, uint8_t header, const uint8_t *pre, size_t pre_size, const void *sound, size_t sound_size);

#endif
