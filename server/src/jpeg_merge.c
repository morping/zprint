/*
 * Join JPEG strips of equal width into one JPEG image without loss.
 *
 * Restart intervals of the strips do not line up across strips, so the output
 * has none. Only the DC coefficients are stored relative to the previous block,
 * they are recoded, everything else is copied bit by bit.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include "jpeg_merge.h"

#define SOF0	0xc0
#define DHT	0xc4
#define RST0	0xd0
#define SOI	0xd8
#define EOI	0xd9
#define SOS	0xda
#define DRI	0xdd

struct strip {
	const uint8_t *data;
	size_t len;
	size_t pos;
	uint32_t acc;
	unsigned int bits;
	uint32_t height;
	uint32_t restart;
	/* DC and AC table of each component */
	uint8_t table[3][2];
};

static void put_byte(struct jpeg_merge *m, uint8_t b)
{
	if (m->len >= m->size) {
		m->error = -ENOMEM;
		return;
	}

	m->out[m->len++] = b;
}

/* Append up to 16 bits of entropy coded data */
static void put_bits(struct jpeg_merge *m, uint32_t value, unsigned int n)
{
	m->acc = (m->acc << n) | (value & ((1U << n) - 1U));
	m->bits += n;

	while (m->bits >= 8) {
		uint8_t b = m->acc >> (m->bits - 8);

		put_byte(m, b);
		/* 0xff is followed by a zero, otherwise it would be a marker */
		if (b == 0xff) {
			put_byte(m, 0);
		}

		m->bits -= 8;
	}
}

/* Next bit of entropy coded data, negative at a marker or the end */
static int get_bit(struct strip *s)
{
	if (s->bits == 0) {
		uint8_t b;

		if (s->pos >= s->len) {
			return -1;
		}

		b = s->data[s->pos];
		if (b == 0xff) {
			if (s->pos + 1 >= s->len || s->data[s->pos + 1] != 0) {
				return -1;
			}

			s->pos++;
		}

		s->pos++;
		s->acc = b;
		s->bits = 8;
	}

	return (s->acc >> --s->bits) & 1;
}

static int get_bits(struct strip *s, unsigned int n)
{
	int v = 0;

	while (n-- > 0) {
		int bit = get_bit(s);

		if (bit < 0) {
			return -1;
		}

		v = (v << 1) | bit;
	}

	return v;
}

static int decode(struct strip *s, const struct jpeg_huff *h)
{
	int32_t code = 0;

	for (unsigned int n = 1; n <= 16; n++) {
		int bit = get_bit(s);

		if (bit < 0) {
			return -1;
		}

		code = (code << 1) | bit;
		if (code <= h->max[n] && code >= h->min[n]) {
			return h->symbol[h->first[n] + code - h->min[n]];
		}
	}

	return -1;
}

/* Parse one or more tables of a DHT segment */
static int add_tables(struct jpeg_merge *m, const uint8_t *p, size_t len)
{
	while (len > 0) {
		struct jpeg_huff *h;
		uint32_t code = 0;
		size_t count = 0;

		if (len < 17 || (p[0] & 0xee) != 0) {
			return -EINVAL;
		}

		h = &m->huff[p[0] >> 4][p[0] & 1];
		memset(h, 0, sizeof(*h));

		for (unsigned int n = 1; n <= 16; n++) {
			unsigned int codes = p[n];

			if (count + codes > 256 || len < 17 + count + codes ||
			    code + codes > (1U << n)) {
				return -EINVAL;
			}

			h->first[n] = count;
			h->min[n] = code;
			h->max[n] = (int32_t)(code + codes) - 1;

			for (unsigned int i = 0; i < codes; i++) {
				uint8_t symbol = p[17 + count];

				h->symbol[count++] = symbol;
				h->code[symbol] = code++;
				h->length[symbol] = n;
			}

			code <<= 1;
		}

		h->defined = 1;
		p += 17 + count;
		len -= 17 + count;
	}

	return 0;
}

/*
 * Parse the segments up to the scan data. The first strip also provides the
 * tables and the header of the output.
 */
static int parse_header(struct jpeg_merge *m, struct strip *s, size_t *sof_height)
{
	const uint8_t *d = s->data;
	bool first = m->header_len == 0;
	bool frame = false;
	size_t pos = 2;

	if (s->len < 4 || d[0] != 0xff || d[1] != SOI) {
		return -EINVAL;
	}

	if (first) {
		put_byte(m, 0xff);
		put_byte(m, SOI);
	}

	while (true) {
		const uint8_t *p;
		size_t len;
		uint8_t marker;

		if (s->len - pos < 4 || d[pos] != 0xff) {
			return -EINVAL;
		}

		marker = d[pos + 1];
		len = (d[pos + 2] << 8) | d[pos + 3];
		if (len < 2 || len > s->len - pos - 2) {
			return -EINVAL;
		}

		p = &d[pos + 4];
		len -= 2;

		if (marker == SOF0) {
			uint32_t width;

			if (len != 15 || p[0] != 8 || p[5] != 3 || p[7] != 0x11 || p[10] != 0x11 ||
			    p[13] != 0x11) {
				return -EINVAL;
			}

			s->height = (p[1] << 8) | p[2];
			width = (p[3] << 8) | p[4];
			if (s->height == 0 || width == 0 || (!first && width != m->width)) {
				return -EINVAL;
			}

			m->width = width;
			*sof_height = pos + 5;
			if (first) {
				m->height_at = m->len + 5;
			}

			frame = true;
		} else if (marker == DHT) {
			if (first && add_tables(m, p, len) != 0) {
				return -EINVAL;
			}
		} else if (marker == DRI) {
			if (len != 2) {
				return -EINVAL;
			}

			s->restart = (p[0] << 8) | p[1];
		} else if (marker == SOS) {
			if (!frame || len != 10 || p[0] != 3) {
				return -EINVAL;
			}

			for (unsigned int c = 0; c < 3; c++) {
				uint8_t t = p[2 + 2 * c];

				if ((t & 0xee) != 0 || !m->huff[0][t >> 4].defined ||
				    !m->huff[1][t & 1].defined) {
					return -EINVAL;
				}

				s->table[c][0] = t >> 4;
				s->table[c][1] = t & 1;
			}
		} else if ((marker >= 0xc1 && marker <= 0xcf) || marker == EOI) {
			/* Not a baseline image */
			return -EINVAL;
		}

		/* The output has no restart markers, everything else is kept */
		if (first && marker != DRI) {
			for (size_t i = 0; i < len + 4; i++) {
				put_byte(m, d[pos + i]);
			}
		}

		pos += len + 4;
		if (marker == SOS) {
			break;
		}
	}

	s->pos = pos;

	return 0;
}

static int copy_block(struct jpeg_merge *m, struct strip *s, unsigned int c, int16_t *pred)
{
	const struct jpeg_huff *dc = &m->huff[0][s->table[c][0]];
	const struct jpeg_huff *ac = &m->huff[1][s->table[c][1]];
	int size, value, diff;
	unsigned int n = 0;

	/* DC: decode the difference, store it relative to the output so far */
	size = decode(s, dc);
	if (size < 0 || size > 11) {
		return -EINVAL;
	}

	value = get_bits(s, size);
	if (value < 0) {
		return -EINVAL;
	}

	if (size > 0 && value < (1 << (size - 1))) {
		value -= (1 << size) - 1;
	}

	*pred = (int16_t)(*pred + value);
	diff = *pred - m->pred[c];
	m->pred[c] = *pred;

	for (value = diff < 0 ? -diff : diff; value != 0; value >>= 1) {
		n++;
	}

	if (dc->length[n] == 0) {
		return -EINVAL;
	}

	put_bits(m, dc->code[n], dc->length[n]);
	put_bits(m, diff < 0 ? diff - 1 : diff, n);

	/* AC: copied unchanged */
	for (unsigned int k = 1; k < 64; k++) {
		int symbol = decode(s, ac);

		if (symbol < 0) {
			return -EINVAL;
		}

		put_bits(m, ac->code[symbol], ac->length[symbol]);

		if (symbol == 0) {
			break;
		}

		k += symbol >> 4;
		size = symbol & 0xf;
		if (k > 63) {
			return -EINVAL;
		}

		value = get_bits(s, size);
		if (value < 0) {
			return -EINVAL;
		}

		put_bits(m, value, size);
	}

	return 0;
}

static int add_strip(struct jpeg_merge *m, const uint8_t *jpeg, size_t len)
{
	struct strip s = {.data = jpeg, .len = len};
	int16_t pred[3] = {0};
	size_t sof_height = 0;
	size_t header_len;
	uint32_t mcus;
	uint8_t rst = 0;
	int ret;

	/* Rows can only be appended below complete 8 line blocks */
	if (m->height % 8 != 0) {
		return -EINVAL;
	}

	ret = parse_header(m, &s, &sof_height);
	if (ret != 0) {
		return ret;
	}

	/* Same tables and layout as the first strip, only the height may differ */
	header_len = s.pos;
	if (m->header_len == 0) {
		if (header_len > sizeof(m->header)) {
			return -EINVAL;
		}

		memcpy(m->header, jpeg, header_len);
		m->header_len = header_len;
	} else if (header_len != m->header_len || memcmp(jpeg, m->header, sof_height) != 0 ||
		   memcmp(jpeg + sof_height + 2, m->header + sof_height + 2,
			  header_len - sof_height - 2) != 0) {
		return -EINVAL;
	}

	if (m->height + s.height > 0xffff) {
		return -EINVAL;
	}

	mcus = ((m->width + 7) / 8) * ((s.height + 7) / 8);

	for (uint32_t i = 0; i < mcus && m->error == 0; i++) {
		if (s.restart != 0 && i != 0 && i % s.restart == 0) {
			/* The rest of the current byte is padding */
			s.bits = 0;
			if (s.len - s.pos < 2 || s.data[s.pos] != 0xff ||
			    s.data[s.pos + 1] != RST0 + rst) {
				return -EINVAL;
			}

			s.pos += 2;
			rst = (rst + 1) % 8;
			memset(pred, 0, sizeof(pred));
		}

		for (unsigned int c = 0; c < 3; c++) {
			ret = copy_block(m, &s, c, &pred[c]);
			if (ret != 0) {
				return ret;
			}
		}
	}

	m->height += s.height;

	return m->error;
}

void jpeg_merge_init(struct jpeg_merge *m, uint8_t *out, size_t size)
{
	memset(m, 0, sizeof(*m));
	m->out = out;
	m->size = size;
}

int jpeg_merge_add(struct jpeg_merge *m, const uint8_t *jpeg, size_t len)
{
	if (m->error == 0) {
		int ret = add_strip(m, jpeg, len);

		m->error = m->error != 0 ? m->error : ret;
	}

	return m->error;
}

long jpeg_merge_finish(struct jpeg_merge *m)
{
	if (m->height == 0 && m->error == 0) {
		m->error = -EINVAL;
	}

	if (m->error == 0) {
		/* Pad the last byte with ones */
		if (m->bits != 0) {
			put_bits(m, 0x7f, 8 - m->bits);
		}

		put_byte(m, 0xff);
		put_byte(m, EOI);
	}

	if (m->error != 0) {
		return m->error;
	}

	m->out[m->height_at] = m->height >> 8;
	m->out[m->height_at + 1] = m->height;

	return m->len;
}
