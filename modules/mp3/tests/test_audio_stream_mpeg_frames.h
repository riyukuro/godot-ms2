/**************************************************************************/
/*  test_audio_stream_mpeg_frames.h                                       */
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

#include "../audio_stream_mpeg_frames.h"

#include "core/math/random_pcg.h"
#include "core/os/thread.h"
#include "servers/audio/audio_server.h"
#include "tests/test_macros.h"

namespace TestAudioStreamMPEGFrames {

constexpr int FRAME = 1152;
// The resampler's output lags the sound by two samples when the rates are the same.
constexpr int LAG = 2;

// Layer II frames at 44100 Hz with noise in the lowest four bands: 64 kbps mono (208 bytes) or 128 kbps stereo (417).
Vector<uint8_t> make_sound(int p_frames, bool p_stereo, uint64_t p_seed = 1) {
	RandomPCG random(p_seed);
	const int bytes = p_stereo ? 417 : 208;
	const int with_bits = p_stereo ? 4 : 2;
	const int allocation = p_stereo ? 22 : 11;
	Vector<uint8_t> data;
	data.resize(p_frames * bytes);
	for (int f = 0; f < p_frames; f++) {
		uint8_t *w = data.ptrw() + f * bytes;
		w[0] = 0xff;
		w[1] = 0xfd;
		w[2] = p_stereo ? 0x80 : 0x40;
		w[3] = p_stereo ? 0x00 : 0xc0;
		for (int i = 4; i < bytes; i++) {
			w[i] = i < 4 + with_bits ? 0x33 : (i < 4 + allocation ? 0 : random.rand() & 0xff);
		}
	}
	return data;
}

// The sound decoded from its start in one go, in the steps of 16-bit audio.
Vector<AudioFrame> decode(const Vector<uint8_t> &p_data, bool p_stereo) {
	const int bytes = p_stereo ? 417 : 208;
	const int channels = p_stereo ? 2 : 1;
	Vector<AudioFrame> out;
	drmp3dec decoder;
	drmp3dec_init(&decoder);
	for (int at = 0; at + bytes <= p_data.size(); at += bytes) {
		float pcm[DRMP3_MAX_SAMPLES_PER_FRAME] = {};
		drmp3dec_frame_info info = {};
		drmp3dec_decode_frame(&decoder, p_data.ptr() + at, bytes, pcm, &info);
		for (int i = 0; i < FRAME; i++) {
			float v[2];
			for (int c = 0; c < channels; c++) {
				v[c] = CLAMP(std::rint(pcm[i * channels + c] * 32767.0f), -32768.0f, 32767.0f) / 32767.0f;
			}
			out.push_back(AudioFrame(v[0], v[channels - 1]));
		}
	}
	return out;
}

Ref<AudioStreamMPEGFrames> make_stream(const Vector<uint8_t> &p_data, bool p_loop = false, int p_fade_in = 0, bool p_keep_decoded = false) {
	Ref<AudioStreamMPEGFrames> stream;
	stream.instantiate();
	stream->set_data(p_data);
	stream->set_loop(p_loop);
	stream->set_fade_in_frames(p_fade_in);
	stream->set_keep_decoded(p_keep_decoded);
	return stream;
}

// A faded sample has the steps of 16-bit audio too.
AudioFrame faded(const AudioFrame &p_frame, int p_at, int p_fade) {
	const float gain = float(p_at) / float(p_fade);
	return AudioFrame(std::rint(std::rint(p_frame.left * 32767.0f) * gain) / 32767.0f, std::rint(std::rint(p_frame.right * 32767.0f) * gain) / 32767.0f);
}

// Mixes as the server does, in steps of 512, at the sound's own rate.
Vector<AudioFrame> mix(const Ref<AudioStreamPlayback> &p_playback, int p_samples) {
	const float scale = AudioServer::get_singleton()->get_mix_rate() / 44100.0f;
	Vector<AudioFrame> out;
	out.resize(p_samples);
	for (int at = 0; at < p_samples; at += 512) {
		p_playback->mix(out.ptrw() + at, scale, MIN(512, p_samples - at));
	}
	return out;
}

// How many samples of the mix from p_at on are not the wanted ones.
template <typename F>
int count_wrong(const Vector<AudioFrame> &p_mixed, F p_wanted) {
	int wrong = 0;
	for (int i = LAG; i < p_mixed.size(); i++) {
		const AudioFrame wanted = p_wanted(i - LAG);
		if (!Math::is_equal_approx(p_mixed[i].left, wanted.left, 1e-6f) || !Math::is_equal_approx(p_mixed[i].right, wanted.right, 1e-6f)) {
			wrong++;
		}
	}
	return wrong;
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] Default values") {
	Ref<AudioStreamMPEGFrames> stream;
	stream.instantiate();
	CHECK_FALSE(stream->is_valid_sound());
	CHECK_FALSE(stream->has_loop());
	CHECK_FALSE(stream->is_keeping_decoded());
	CHECK(stream->get_fade_in_frames() == 0);
	CHECK(stream->get_length() == 0.0);
	ERR_PRINT_OFF;
	CHECK(stream->instantiate_playback().is_null());
	ERR_PRINT_ON;
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] Format and length") {
	for (bool stereo : { false, true }) {
		Vector<uint8_t> data = make_sound(5, stereo);
		data.resize_initialized(data.size() + 31); // Zero padding.
		Ref<AudioStreamMPEGFrames> stream = make_stream(data);
		CHECK(stream->is_valid_sound());
		CHECK(stream->is_stereo() == stereo);
		CHECK(stream->get_mix_rate() == 44100);
		CHECK(stream->get_frame_count() == 5 * FRAME);
		CHECK(stream->get_length() == doctest::Approx(5 * FRAME / 44100.0));
	}
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] Damaged data is refused") {
	const Vector<uint8_t> whole = make_sound(3, false);
	ERR_PRINT_OFF;
	SUBCASE("Every cut inside a frame") {
		int taken = 0;
		for (int size = 1; size < whole.size(); size++) {
			taken += make_stream(whole.slice(0, size))->is_valid_sound() ? 1 : 0;
		}
		CHECK(taken == 2); // One and two whole frames.
	}
	SUBCASE("A frame of another format") {
		Vector<uint8_t> data = whole;
		data.append_array(make_sound(1, true));
		CHECK_FALSE(make_stream(data)->is_valid_sound());
	}
	SUBCASE("Bytes that are no frame") {
		Vector<uint8_t> data = whole;
		data.push_back(1);
		CHECK_FALSE(make_stream(data)->is_valid_sound());
	}
	SUBCASE("A refused sound leaves nothing of the one before") {
		Ref<AudioStreamMPEGFrames> stream = make_stream(whole);
		stream->set_data(whole.slice(0, 100));
		CHECK_FALSE(stream->is_valid_sound());
		CHECK(stream->get_length() == 0.0);
	}
	ERR_PRINT_ON;
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] Plays what the whole sound decodes to") {
	for (bool stereo : { false, true }) {
		const Vector<uint8_t> data = make_sound(6, stereo);
		const Vector<AudioFrame> wanted = decode(data, stereo);
		Ref<AudioStreamPlayback> playback = make_stream(data)->instantiate_playback();
		playback->start();
		const Vector<AudioFrame> mixed = mix(playback, wanted.size() + 1000);
		CHECK(count_wrong(mixed, [&](int i) { return i < wanted.size() ? wanted[i] : AudioFrame(0, 0); }) == 0);
		CHECK_FALSE(playback->is_playing());

		int loud = 0;
		for (const AudioFrame &frame : wanted) {
			loud += Math::abs(frame.left) > 0.001f ? 1 : 0;
		}
		CHECK(loud > wanted.size() / 2);
	}
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] A start inside the sound continues it exactly") {
	const Vector<uint8_t> data = make_sound(8, true);
	const Vector<AudioFrame> wanted = decode(data, true);
	Ref<AudioStreamMPEGFrames> stream = make_stream(data);
	for (int from : { 1, FRAME - 1, FRAME, 3 * FRAME + 77, 7 * FRAME + 1151 }) {
		Ref<AudioStreamPlayback> playback = stream->instantiate_playback();
		playback->start((from + 0.5) / 44100.0);
		CHECK(count_wrong(mix(playback, 3000), [&](int i) { return from + i < wanted.size() ? wanted[from + i] : AudioFrame(0, 0); }) == 0);
	}
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] Loop and fade-in") {
	const Vector<uint8_t> data = make_sound(3, false);
	const Vector<AudioFrame> sound = decode(data, false);
	const int length = sound.size();
	for (int fade : { 0, 500, length + 200 }) {
		Ref<AudioStreamMPEGFrames> stream = make_stream(data, true, fade);
		Ref<AudioStreamPlayback> playback = stream->instantiate_playback();
		playback->start();
		const Vector<AudioFrame> mixed = mix(playback, 4 * length);
		CHECK(count_wrong(mixed, [&](int i) {
			// Each pass starts with a cleared decoder, so it is the first one again.
			AudioFrame frame = sound[i % length];
			return i < fade ? faded(frame, i, fade) : frame;
		}) == 0);
		CHECK(playback->is_playing());
		CHECK(playback->get_loop_count() >= 2);
		CHECK(playback->get_playback_position() * 44100.0 >= fade - 0.5);
		CHECK(playback->get_playback_position() * 44100.0 <= fade + length + 0.5);
	}
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] Starts outside the sound") {
	const Vector<uint8_t> data = make_sound(3, false);
	const Vector<AudioFrame> sound = decode(data, false);
	const int length = sound.size();
	for (double from : { -1.0, double(Math::NaN), double(Math::INF), 1e300, 100.0 }) {
		Ref<AudioStreamPlayback> once = make_stream(data)->instantiate_playback();
		once->start(from);
		mix(once, 2000);
		CHECK(once->is_playing() == !(from > 0));
		Ref<AudioStreamPlayback> loop = make_stream(data, true, 100)->instantiate_playback();
		loop->start(from);
		mix(loop, 2000);
		CHECK(loop->is_playing());
	}
	Ref<AudioStreamPlayback> loop = make_stream(data, true)->instantiate_playback();
	loop->start((5 * length + 321.5) / 44100.0);
	CHECK(count_wrong(mix(loop, 2000), [&](int i) { return sound[(321 + i) % length]; }) == 0);
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] A frame that does not decode is silent and keeps its length") {
	Vector<uint8_t> data = make_sound(4, false);
	// More bits asked for than the second frame has.
	for (int i = 4; i < 15; i++) {
		data.write[208 + i] = 0xff;
	}
	Ref<AudioStreamPlayback> playback = make_stream(data)->instantiate_playback();
	playback->start();
	const Vector<AudioFrame> mixed = mix(playback, 4 * FRAME + LAG);
	bool silent = true;
	for (int i = FRAME + LAG; i < 2 * FRAME + LAG; i++) {
		silent = silent && mixed[i].left == 0.0f;
	}
	CHECK(silent);
	const Vector<AudioFrame> rest = decode(data.slice(2 * 208), false);
	int wrong = 0;
	for (int i = 0; i < rest.size(); i++) {
		wrong += Math::is_equal_approx(mixed[2 * FRAME + LAG + i].left, rest[i].left, 1e-6f) ? 0 : 1;
	}
	CHECK(wrong == 0);
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] A voice keeps its sound when the stream gets another") {
	const Vector<uint8_t> data = make_sound(4, false, 1);
	const Vector<AudioFrame> wanted = decode(data, false);
	Ref<AudioStreamMPEGFrames> stream = make_stream(data);
	Ref<AudioStreamPlayback> playback = stream->instantiate_playback();
	playback->start();
	mix(playback, 512);
	stream->set_data(make_sound(1, true, 2));
	CHECK(count_wrong(mix(playback, 2000), [&](int i) { return wanted[512 + i]; }) == 0);
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] A stream that keeps its decoded frames drops them with the sound") {
	Ref<AudioStreamMPEGFrames> stream = make_stream(make_sound(4, false, 1), false, 0, true);
	Ref<AudioStreamPlayback> first = stream->instantiate_playback();
	first->start();
	mix(first, 3 * FRAME);
	const Vector<uint8_t> data = make_sound(4, false, 2);
	const Vector<AudioFrame> wanted = decode(data, false);
	stream->set_data(data);
	Ref<AudioStreamPlayback> second = stream->instantiate_playback();
	second->start();
	CHECK(count_wrong(mix(second, 3 * FRAME), [&](int i) { return wanted[i]; }) == 0);
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] A seek while it plays") {
	const Vector<uint8_t> data = make_sound(8, false);
	const Vector<AudioFrame> wanted = decode(data, false);
	Ref<AudioStreamPlayback> playback = make_stream(data)->instantiate_playback();
	playback->start();
	mix(playback, 700);
	for (int to : { 5 * FRAME + 9, 40, 2 * FRAME }) {
		playback->seek((to + 0.5) / 44100.0);
		CHECK(int(playback->get_playback_position() * 44100.0 + 0.5) == to);
		CHECK(count_wrong(mix(playback, 1500), [&](int i) { return wanted[to + i]; }) == 0);
	}
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] Voices that share the decoded frames sound as those that do not") {
	const Vector<uint8_t> data = make_sound(8, true);
	const Vector<AudioFrame> sound = decode(data, true);
	const int length = sound.size();
	Ref<AudioStreamMPEGFrames> stream = make_stream(data, true, 500, true);

	// The second starts past what the first has decoded, so it leaves a gap. The third meets frames that are there, then the
	// gap, then the second's frames, and goes round.
	const int starts[] = { 0, 5 * FRAME + 77, FRAME + 3 };
	Ref<AudioStreamPlayback> voices[3];
	for (int v = 0; v < 3; v++) {
		voices[v] = stream->instantiate_playback();
		voices[v]->start((starts[v] + 0.5) / 44100.0);
		const Vector<AudioFrame> mixed = mix(voices[v], v == 2 ? 2 * length : 2000);
		CHECK(count_wrong(mixed, [&](int i) {
			const int at = starts[v] + i;
			return at < 500 ? faded(sound[at], at, 500) : sound[at % length];
		}) == 0);
	}
	// The first goes on over frames the others decoded.
	CHECK(count_wrong(mix(voices[0], length), [&](int i) { return sound[(2000 + i) % length]; }) == 0);
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] Voices on several threads share the decoded frames") {
	const Vector<uint8_t> data = make_sound(20, false);
	const Vector<AudioFrame> sound = decode(data, false);
	for (int round = 0; round < 20; round++) {
		Ref<AudioStreamMPEGFrames> stream = make_stream(data, false, 0, true);
		struct Job {
			Ref<AudioStreamPlayback> playback;
			Vector<AudioFrame> mixed;
		} jobs[4];
		Thread threads[4];
		for (int i = 0; i < 4; i++) {
			jobs[i].playback = stream->instantiate_playback();
			jobs[i].playback->start();
			threads[i].start([](void *p_job) {
				Job *job = (Job *)p_job;
				job->mixed = mix(job->playback, 20 * FRAME);
			},
					&jobs[i]);
		}
		for (int i = 0; i < 4; i++) {
			threads[i].wait_to_finish();
			CHECK(count_wrong(jobs[i].mixed, [&](int s) { return sound[s]; }) == 0);
		}
	}
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] A limit on the decodes of one step's starts") {
	// A step of its own for each call, unlike any the server is in.
	static uint64_t step = uint64_t(1) << 60;
	step += 2;
	MPEGFramesStarts::max_decodes = 0;
	step++;
	for (int i = 0; i < 200; i++) {
		CHECK(MPEGFramesStarts::may_start(step, 3, 0));
	}

	MPEGFramesStarts::max_decodes = 50;
	SUBCASE("99 voices start in two steps") {
		int waited[99] = {};
		bool started[99] = {};
		int in_step[3] = {};
		for (int s = 0; s < 3; s++) {
			step++;
			for (int v = 0; v < 99; v++) {
				if (!started[v]) {
					started[v] = MPEGFramesStarts::may_start(step, 1, waited[v]);
					waited[v] += !started[v];
					in_step[s] += started[v];
				}
			}
		}
		CHECK(in_step[0] == 50);
		CHECK(in_step[1] == 49);
	}
	SUBCASE("Those that waited come before new ones, whatever the order they are asked in") {
		step++;
		for (int v = 0; v < 90; v++) {
			CHECK(MPEGFramesStarts::may_start(step, 1, 0) == (v < 50));
		}
		step++;
		for (int v = 0; v < 20; v++) {
			CHECK(MPEGFramesStarts::may_start(step, 1, 0) == (v < 10));
		}
		for (int v = 0; v < 40; v++) {
			CHECK(MPEGFramesStarts::may_start(step, 1, 1));
		}
	}
	SUBCASE("A start that alone is over the limit goes, and none waits for ever") {
		MPEGFramesStarts::max_decodes = 2;
		step++;
		CHECK(MPEGFramesStarts::may_start(step, 2, 0));
		CHECK_FALSE(MPEGFramesStarts::may_start(step, 2, 0));
		step += 2; // The voice put off did not come up in the step between.
		CHECK(MPEGFramesStarts::may_start(step, 3, 0));
		CHECK_FALSE(MPEGFramesStarts::may_start(step, 3, 0));
		CHECK_FALSE(MPEGFramesStarts::may_start(step, 3, 7));
		CHECK(MPEGFramesStarts::may_start(step, 3, 8));
	}
	MPEGFramesStarts::max_decodes = 0;
}

TEST_CASE("[Audio][AudioStreamMPEGFrames] A voice that is put off starts late and whole") {
	const Vector<uint8_t> data = make_sound(6, false);
	const Vector<AudioFrame> sound = decode(data, false);
	Ref<AudioStreamMPEGFrames> stream = make_stream(data);
	Ref<AudioStreamMPEGFrames> sharing = make_stream(data, false, 0, true);
	Ref<AudioStreamPlayback> ahead = sharing->instantiate_playback();
	ahead->start();
	mix(ahead, 512);

	// The step does not move on between these calls, so the second voice waits until it has waited long enough.
	MPEGFramesStarts::max_decodes = 1;
	const uint64_t step = AudioServer::get_singleton()->get_mixed_frames();
	Ref<AudioStreamPlayback> first = stream->instantiate_playback();
	Ref<AudioStreamPlayback> second = stream->instantiate_playback();
	Ref<AudioStreamPlayback> shared = sharing->instantiate_playback();
	first->start();
	second->start();
	shared->start();
	const Vector<AudioFrame> first_mixed = mix(first, 4096);
	const Vector<AudioFrame> second_mixed = mix(second, 8192);
	const Vector<AudioFrame> shared_mixed = mix(shared, 4096);
	// It sounds already: a new place in it does not wait.
	first->seek(3000.5 / 44100.0);
	const Vector<AudioFrame> moved = mix(first, 1024);
	const bool same_step = step == AudioServer::get_singleton()->get_mixed_frames();
	MPEGFramesStarts::max_decodes = 0;

	CHECK(count_wrong(first_mixed, [&](int i) { return sound[i]; }) == 0);
	CHECK(count_wrong(shared_mixed, [&](int i) { return sound[i]; }) == 0);
	CHECK(count_wrong(moved, [&](int i) { return sound[3000 + i]; }) == 0);
	int silent = 0;
	while (silent < second_mixed.size() && second_mixed[silent].left == 0 && second_mixed[silent].right == 0) {
		silent++;
	}
	const int late = silent / 512 * 512;
	CHECK(late <= 8 * 512);
	if (same_step) {
		CHECK(late == 8 * 512);
	}
	CHECK(count_wrong(second_mixed.slice(late), [&](int i) { return i < sound.size() ? sound[i] : AudioFrame(0, 0); }) == 0);
}

} // namespace TestAudioStreamMPEGFrames
