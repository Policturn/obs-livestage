/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). SHA-1 implementation (FIPS 180-1), Base64,
 * WebSocket frame helpers (RFC 6455).
 */
#include "ws-util.hpp"

#include <cstring>

namespace livestage {

/* ---------------------------------------------------------------- SHA-1 */

struct Sha1Ctx {
	uint32_t h[5];
	uint64_t len = 0;
	uint8_t block[64];
	size_t block_len = 0;
};

static uint32_t rol32(uint32_t v, int b)
{
	return (v << b) | (v >> (32 - b));
}

static void sha1_init(Sha1Ctx &c)
{
	c.h[0] = 0x67452301;
	c.h[1] = 0xEFCDAB89;
	c.h[2] = 0x98BADCFE;
	c.h[3] = 0x10325476;
	c.h[4] = 0xC3D2E1F0;
	c.len = 0;
	c.block_len = 0;
}

static void sha1_block(Sha1Ctx &c, const uint8_t *p)
{
	uint32_t w[80];
	for (int i = 0; i < 16; ++i) {
		w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 |
		       (uint32_t)p[i * 4 + 2] << 8 | (uint32_t)p[i * 4 + 3];
	}
	for (int i = 16; i < 80; ++i) {
		w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
	}
	uint32_t a = c.h[0], b = c.h[1], d = c.h[2], e = c.h[3], f = c.h[4];
	for (int i = 0; i < 80; ++i) {
		uint32_t k, tmp;
		if (i < 20) {
			k = 0x5A827999;
			tmp = (b & d) | ((~b) & e);
		} else if (i < 40) {
			k = 0x6ED9EBA1;
			tmp = b ^ d ^ e;
		} else if (i < 60) {
			k = 0x8F1BBCDC;
			tmp = (b & d) | (b & e) | (d & e);
		} else {
			k = 0xCA62C1D6;
			tmp = b ^ d ^ e;
		}
		uint32_t t = rol32(a, 5) + tmp + f + k + w[i];
		f = e;
		e = d;
		d = rol32(b, 30);
		b = a;
		a = t;
	}
	c.h[0] += a;
	c.h[1] += b;
	c.h[2] += d;
	c.h[3] += e;
	c.h[4] += f;
}

static void sha1_update(Sha1Ctx &c, const uint8_t *data, size_t len)
{
	c.len += len;
	while (len) {
		size_t take = 64 - c.block_len;
		if (take > len)
			take = len;
		memcpy(c.block + c.block_len, data, take);
		c.block_len += take;
		data += take;
		len -= take;
		if (c.block_len == 64) {
			sha1_block(c, c.block);
			c.block_len = 0;
		}
	}
}

static void sha1_final(Sha1Ctx &c, uint8_t out[20])
{
	uint64_t bits = c.len * 8;
	uint8_t pad = 0x80;
	sha1_update(c, &pad, 1);
	uint8_t zero = 0;
	while (c.block_len != 56)
		sha1_update(c, &zero, 1);
	uint8_t len_be[8];
	for (int i = 0; i < 8; ++i)
		len_be[i] = (uint8_t)(bits >> (56 - i * 8));
	sha1_update(c, len_be, 8);
	for (int i = 0; i < 5; ++i) {
		out[i * 4] = (uint8_t)(c.h[i] >> 24);
		out[i * 4 + 1] = (uint8_t)(c.h[i] >> 16);
		out[i * 4 + 2] = (uint8_t)(c.h[i] >> 8);
		out[i * 4 + 3] = (uint8_t)(c.h[i]);
	}
}

std::string sha1(std::string_view data)
{
	Sha1Ctx c;
	sha1_init(c);
	sha1_update(c, (const uint8_t *)data.data(), data.size());
	uint8_t digest[20];
	sha1_final(c, digest);
	return std::string((const char *)digest, 20);
}

/* -------------------------------------------------------------- Base64 */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(const uint8_t *data, size_t len)
{
	std::string out;
	out.reserve((len + 2) / 3 * 4);
	size_t i = 0;
	for (; i + 3 <= len; i += 3) {
		uint32_t v = (uint32_t)data[i] << 16 | (uint32_t)data[i + 1] << 8 | data[i + 2];
		out += B64[(v >> 18) & 63];
		out += B64[(v >> 12) & 63];
		out += B64[(v >> 6) & 63];
		out += B64[v & 63];
	}
	size_t rem = len - i;
	if (rem == 1) {
		uint32_t v = (uint32_t)data[i] << 16;
		out += B64[(v >> 18) & 63];
		out += B64[(v >> 12) & 63];
		out += "==";
	} else if (rem == 2) {
		uint32_t v = (uint32_t)data[i] << 16 | (uint32_t)data[i + 1] << 8;
		out += B64[(v >> 18) & 63];
		out += B64[(v >> 12) & 63];
		out += B64[(v >> 6) & 63];
		out += '=';
	}
	return out;
}

std::string ws_accept_key(std::string_view client_key)
{
	std::string combined(client_key);
	combined += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
	std::string digest = sha1(combined);
	return base64_encode((const uint8_t *)digest.data(), digest.size());
}

/* --------------------------------------------------------------- frames */

static void push_be_len(std::vector<uint8_t> &out, uint64_t len)
{
	if (len < 126) {
		out.push_back((uint8_t)len);
	} else if (len <= 0xFFFF) {
		out.push_back(126);
		out.push_back((uint8_t)(len >> 8));
		out.push_back((uint8_t)len);
	} else {
		out.push_back(127);
		for (int i = 7; i >= 0; --i)
			out.push_back((uint8_t)(len >> (i * 8)));
	}
}

static std::vector<uint8_t> server_frame(uint8_t opcode, const uint8_t *data, size_t len)
{
	std::vector<uint8_t> out;
	out.reserve(len + 10);
	out.push_back(0x80 | opcode);
	push_be_len(out, len);
	out.insert(out.end(), data, data + len);
	return out;
}

std::vector<uint8_t> ws_text_frame(std::string_view payload)
{
	return server_frame(0x1, (const uint8_t *)payload.data(), payload.size());
}

std::vector<uint8_t> ws_binary_frame(const uint8_t *data, size_t len)
{
	return server_frame(0x2, data, len);
}

std::vector<uint8_t> ws_pong_frame(const uint8_t *payload, size_t len)
{
	std::vector<uint8_t> out;
	out.push_back(0x8A); /* FIN | pong */
	push_be_len(out, len);
	out.insert(out.end(), payload, payload + len);
	return out;
}

std::vector<uint8_t> ws_close_frame()
{
	return {0x88, 0x00};
}

WsFrame ws_parse_frame(std::vector<uint8_t> &buf, bool from_client)
{
	WsFrame f;
	if (buf.size() < 2)
		return f;
	f.fin = (buf[0] & 0x80) != 0;
	f.opcode = buf[0] & 0x0F;
	bool masked = (buf[1] & 0x80) != 0;
	uint64_t len = buf[1] & 0x7F;
	size_t header = 2;
	if (len == 126) {
		if (buf.size() < 4)
			return f;
		len = (uint64_t)buf[2] << 8 | buf[3];
		header = 4;
	} else if (len == 127) {
		if (buf.size() < 10)
			return f;
		len = 0;
		for (int i = 0; i < 8; ++i)
			len = len << 8 | buf[2 + i];
		header = 10;
	}
	if (masked != from_client || len > 16 * 1024 * 1024) {
		/* server frames arrive unmasked, client frames masked */
		return f;
	}
	size_t mask_len = masked ? 4 : 0;
	size_t total = header + mask_len + (size_t)len;
	if (buf.size() < total)
		return f; /* need more data */
	const uint8_t *mask = buf.data() + header;
	f.payload.assign(buf.begin() + header + mask_len, buf.begin() + total);
	if (masked) {
		for (size_t i = 0; i < f.payload.size(); ++i)
			f.payload[i] ^= mask[i % 4];
	}
	buf.erase(buf.begin(), buf.begin() + total);
	f.valid = true;
	return f;
}

} // namespace livestage
