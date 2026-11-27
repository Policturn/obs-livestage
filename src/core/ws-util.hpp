/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Small helpers for the WebSocket handshake
 * (RFC 6455): SHA-1, Base64, frame building/parsing.
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace livestage {

std::string sha1(std::string_view data);
std::string base64_encode(const uint8_t *data, size_t len);
std::string ws_accept_key(std::string_view client_key);

/* Build a server->client text frame (unmasked, as required for servers). */
std::vector<uint8_t> ws_text_frame(std::string_view payload);

/* Build a server->client binary frame (unmasked). */
std::vector<uint8_t> ws_binary_frame(const uint8_t *data, size_t len);

/* Build a pong frame echoing a ping payload. */
std::vector<uint8_t> ws_pong_frame(const uint8_t *payload, size_t len);

/* Build a close frame. */
std::vector<uint8_t> ws_close_frame();

/* Parsed client frame (clients must mask). */
struct WsFrame {
	uint8_t opcode = 0;
	bool fin = true;
	std::vector<uint8_t> payload;
	bool valid = false;
};

/* Try to parse one frame from buf. On success, removes its bytes from buf
 * and returns it. `from_client` frames must be masked (server->client
 * traffic is unmasked). Returns valid=false when more data is needed. */
WsFrame ws_parse_frame(std::vector<uint8_t> &buf, bool from_client = false);

} // namespace livestage
