/**************************************************************************/
/*  mpeg_frame_run.h                                                      */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#include <cstddef>
#include <cstdint>

// The frames of an MPEG audio layer I or II sound held as whole frames one after another, then zero padding (the way sound
// banks store a sample). Reads only inside the given bytes, whatever they hold.
struct MpegFrameRun {
	struct Header {
		int bytes = 0; // The whole frame, 0: no valid header.
		int samples = 0; // Per channel.
		int rate = 0;
		int channels = 0;
		int layer = 0;
		int version = 0; // The header's two bits.
	};

	static Header read_header(const uint8_t *p_data, size_t p_size, size_t p_at) {
		Header h;
		if (p_at > p_size || p_size - p_at < 4) {
			return h;
		}
		const uint8_t *b = p_data + p_at;
		if (b[0] != 0xff || (b[1] & 0xe0) != 0xe0) {
			return h;
		}
		const int version = (b[1] >> 3) & 3;
		const int layer = 4 - ((b[1] >> 1) & 3);
		const int rate_index = b[2] >> 4;
		const int frequency_index = (b[2] >> 2) & 3;
		const int padding = (b[2] >> 1) & 1;
		if (version == 1 || layer == 4 || layer == 3 || rate_index == 0 || rate_index == 15 || frequency_index == 3) {
			return h;
		}
		static const int frequencies[3] = { 44100, 48000, 32000 };
		static const int kbps[2][2][15] = {
			{ { 0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256 },
					{ 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 } },
			{ { 0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448 },
					{ 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 } },
		};
		const int rate = frequencies[frequency_index] >> (version == 3 ? 0 : (version == 2 ? 1 : 2));
		const int bits = kbps[version == 3 ? 1 : 0][layer - 1][rate_index] * 1000;
		h.samples = layer == 1 ? 384 : 1152;
		h.bytes = layer == 1 ? (12 * bits / rate + padding) * 4 : 144 * bits / rate + padding;
		h.rate = rate;
		h.channels = (b[3] >> 6) == 3 ? 1 : 2;
		h.layer = layer;
		h.version = version;
		return h;
	}

	// Calls p_frame(offset, bytes) for each frame. Returns the frame count; 0 when the bytes are anything else than a run of
	// whole frames of one format and zero padding, so a cut or damaged sound is refused whole.
	template <typename F>
	static int read(const uint8_t *p_data, size_t p_size, Header &r_format, F p_frame) {
		r_format = read_header(p_data, p_size, 0);
		int count = 0;
		size_t at = 0;
		while (at < p_size) {
			const Header h = read_header(p_data, p_size, at);
			if (h.bytes == 0 || (size_t)h.bytes > p_size - at || h.rate != r_format.rate || h.channels != r_format.channels || h.layer != r_format.layer || h.version != r_format.version) {
				break; // Anything but padding is refused below.
			}
			p_frame(at, h.bytes);
			at += h.bytes;
			count++;
		}
		for (; at < p_size; at++) {
			if (p_data[at] != 0) {
				return 0;
			}
		}
		return count;
	}
};
