/*
 *  Reads an IAMF stream with libiamf and gives its sound in 16 bits. No type of
 *  the library appears here: its headers and GPAC's are never together.
 */
#ifndef IA_READER_H
#define IA_READER_H

#include <stddef.h>
#include <stdint.h>

typedef struct IaReader IaReader;

typedef struct
{
	unsigned int rate, channels;
	unsigned int frame;     /* samples of a frame, at most */
	const char *codec;
	unsigned int elements;  /* sounds that are mixed */
	int ambisonics;         /* one of them is a sound field */
} IaInfo;

enum
{
	IA_ERR_DATA = -1,   /* not a stream that can be read */
	IA_ERR_MEMORY = -2,
	IA_ERR_NEW = -3     /* another sequence begins: open it from here */
};

/* data: the descriptors, and what follows them if anything does; *used says
 * where they end. mix: the identifier of the mix, -1 for the one that suits the
 * loudspeakers best. speakers: 0 for stereo, else an IAMF_SoundSystem. */
IaReader *ia_open(const uint8_t *data, size_t size, size_t *used, long long mix, int speakers, int *err);
void ia_info(const IaReader *ia, IaInfo *info);
/* One frame at most: samples of each channel, 0 if more data is needed, or an
 * error. The silence that the encoder added is already cut. *pcm is interleaved
 * and stays until the next call. size 0: what remains at the end. */
int ia_decode(IaReader *ia, const uint8_t *data, size_t size, size_t *used, const int16_t **pcm);
void ia_close(IaReader *ia);

#endif
