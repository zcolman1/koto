/*
 * Copyright (c) 2011 Apple Inc. All rights reserved.
 *
 * @APPLE_APACHE_LICENSE_HEADER_START@
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * @APPLE_APACHE_LICENSE_HEADER_END@
 */

#ifndef R1_DECODERS_ALAC_FRAME_H
#define R1_DECODERS_ALAC_FRAME_H

#include <stddef.h>
#include <stdint.h>

/* The ALAC frame layer: a C port of Apple's ALACDecoder.cpp (codec/ of
 * https://github.com/macosforge/alac, the commit in third_party/alac/VERSION),
 * over Apple's own C files in third_party/alac (unchanged). Changed from
 * Apple's:
 *   - C, not a C++ class, so the build needs no C++ or libstdc++.
 *   - Output: interleaved, left-justified int32 (src/decoders/decoder.h),
 *     not packed 16/20/24/32-bit samples.
 *   - Bounds: the packet is copied into a zero-padded buffer, and every read
 *     the bitstream asks for (headers, an uncompressed frame, the shifted-off
 *     bytes, the entropy coder's input) is checked against the packet's end
 *     first; a frame's sample count is checked against the frame length and
 *     the caller's buffer. Apple's leaves that to the client. Header values
 *     no encoder writes and Apple's routines would shift by 32 or more (a
 *     channel over 32 bits wide, mix bits over 31, shifted-off bytes in an
 *     uncompressed frame) are refused.
 *   - The cookie is read byte by byte (big-endian, unaligned), and its frame
 *     length, depth, channels and kb (a shift count, at most 31) are checked.
 *   - A packet that ends (END) before every channel is decoded, holds a
 *     channel pair where only one channel remains, or gives its elements
 *     different frame counts, is an error; Apple's zero-fills the missing
 *     channels, or leaves them as whatever the buffer held. */
typedef struct alac_dec alac_dec_t;

/* From the magic cookie: the 24-byte ALACSpecificConfig, optionally wrapped
 * in 'frma' and 'alac' atoms (as older encoders wrote it). NULL with a
 * message in err when it is short, of a newer version, has a kb over 31, or
 * is outside what we play: 1-2 channels, 16, 20, 24 or 32 bits, 1-16384
 * frames a packet. */
alac_dec_t *alac_dec_create(const uint8_t *cookie, size_t len, char *err, size_t errlen);

/* Decode one packet into out (room for cap frames): the frames decoded, as
 * left-justified int32 (a 24-bit sample s is s << 8), or -1 when the packet
 * is malformed (see above) or holds more than cap frames. Handles the SCE,
 * CPE, FIL, DSE and END elements (an LFE as an SCE, as Apple's does). No
 * allocation unless the packet is larger than any before it. */
long alac_dec_decode(alac_dec_t *a, const uint8_t *pkt, size_t len, int32_t *out, long cap);

/* Frames in a full packet (the cookie's frameLength). */
uint32_t alac_dec_frame_length(const alac_dec_t *a);
/* The cookie's numChannels (1-2), bitDepth (16, 20, 24 or 32) and sampleRate
 * (0 when it gives none). */
uint8_t alac_dec_channels(const alac_dec_t *a);
uint8_t alac_dec_bit_depth(const alac_dec_t *a);
uint32_t alac_dec_sample_rate(const alac_dec_t *a);

void alac_dec_destroy(alac_dec_t *a);

#endif
