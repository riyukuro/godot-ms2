/**************************************************************************/
/*  audio_stream_mpeg_frames.cpp                                          */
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

#include "audio_stream_mpeg_frames.h"

#include "mpeg_frame_run.h"

#include "core/object/class_db.h"
#include "servers/audio/audio_server.h"

// The same types as the decoder's implementation in audio_stream_mp3.cpp, which gives floats.
static_assert(DRMP3_MAX_SAMPLES_PER_FRAME >= 1152 * 2);

MPEGFramesDecoded::MPEGFramesDecoded(int p_frames, int p_frame_values) :
		frame_values(p_frame_values) {
	states = memnew_arr(std::atomic<uint8_t>, p_frames);
	for (int i = 0; i < p_frames; i++) {
		states[i].store(STATE_NONE, std::memory_order_relaxed);
	}
	// Not cleared: the memory is touched where it is first written.
	samples = (int16_t *)memalloc(size_t(p_frames) * p_frame_values * sizeof(int16_t));
}

MPEGFramesDecoded::~MPEGFramesDecoded() {
	memfree(samples);
	memdelete_arr(states);
}

void MPEGFramesDecoded::keep_frame(int p_frame, const int16_t *p_samples) {
	if (!samples) {
		return; // There was no memory for them.
	}
	uint8_t none = STATE_NONE;
	if (states[p_frame].compare_exchange_strong(none, STATE_BEING_DECODED, std::memory_order_acquire, std::memory_order_relaxed)) {
		memcpy(samples + int64_t(p_frame) * frame_values, p_samples, frame_values * sizeof(int16_t));
		states[p_frame].store(STATE_READY, std::memory_order_release);
	}
}

bool MPEGFramesStarts::may_start(uint64_t p_step, int p_decodes, int p_waited) {
	const int max = max_decodes.load(std::memory_order_relaxed);
	if (max <= 0) {
		return true;
	}
	lock.lock();
	if (step != p_step) {
		waiting = p_step == step + 1 ? put_off : 0; // A voice put off longer ago has been stopped since.
		step = p_step;
		decoded = 0;
		put_off = 0;
	}
	if (p_waited > 0) {
		waiting = MAX(0, waiting - p_decodes);
	}
	const int before_it = decoded + (p_waited > 0 ? 0 : waiting);
	const bool start = before_it == 0 || before_it + p_decodes <= max || p_waited >= MAX_STEPS_WAITED;
	if (start) {
		decoded += p_decodes;
	} else {
		put_off += p_decodes;
	}
	lock.unlock();
	return start;
}

bool AudioStreamPlaybackMPEGFrames::_may_start(int64_t p_position) const {
	if (current_frame >= 0 || !active.is_set()) {
		return true; // It sounds already: silence would be a gap in it. Or it has been stopped.
	}
	const int frame = int(p_position % length / frame_samples);
	if (shared.is_valid() && shared->get_frame(frame)) {
		return true;
	}
	const AudioServer *server = AudioServer::get_singleton();
	return MPEGFramesStarts::may_start(server->get_mixed_frames() / MAX(1, server->thread_get_mix_buffer_size()), 1 + MIN(frame, WARM_UP_FRAMES), steps_waited);
}

// Decodes the frame the decoder is at into own_samples.
void AudioStreamPlaybackMPEGFrames::_decode(int p_frame) {
	const uint32_t from = offsets[p_frame];
	const uint32_t to = p_frame + 1 < offsets.size() ? offsets[p_frame + 1] : uint32_t(data.size());
	const MpegFrameRun::Header header = MpegFrameRun::read_header(data.ptr(), data.size(), from);

	float pcm[DRMP3_MAX_SAMPLES_PER_FRAME];
	drmp3dec_frame_info info = {};
	const int got = drmp3dec_decode_frame(&decoder, data.ptr() + from, MIN(uint32_t(header.bytes), to - from), pcm, &info);
	decoder_frame = p_frame + 1;

	const int values = frame_samples * channels;
	if (got != frame_samples || info.channels != channels) {
		// A damaged frame is silent and keeps its length.
		memset(own_samples, 0, values * sizeof(int16_t));
		return;
	}
	for (int i = 0; i < values; i++) {
		own_samples[i] = int16_t(CLAMP(std::rint(pcm[i] * 32767.0f), -32768.0f, 32767.0f));
	}
}

void AudioStreamPlaybackMPEGFrames::_load_frame(int p_frame) {
	current_frame = p_frame;
	if (shared.is_valid()) {
		samples = shared->get_frame(p_frame);
		if (samples) {
			return;
		}
	}

	// The first frame always gets a new decoder (decoder_frame is never 0), so each pass of a loop is the same.
	if (decoder_frame != p_frame) {
		drmp3dec_init(&decoder);
		for (int i = MAX(0, p_frame - WARM_UP_FRAMES); i < p_frame; i++) {
			_decode(i);
		}
	}
	_decode(p_frame);
	samples = own_samples;
	if (shared.is_valid()) {
		shared->keep_frame(p_frame, own_samples);
	}
}

// Positions count from the start of the faded first pass. A loop goes back by one length each time, so past the fade-in its
// position stays in [fade_in, fade_in + length).
int AudioStreamPlaybackMPEGFrames::_mix_internal(AudioFrame *p_buffer, int p_frames) {
	int done = 0;
	int64_t at = position.get();
	const int64_t end = loop ? fade_in + length : length;

	while (active.is_set() && done < p_frames) {
		if (at >= end) {
			if (!loop) {
				active.clear();
				break;
			}
			at -= length;
			loops.increment();
		}

		const int64_t in_sound = at % length;
		const int frame = int(in_sound / frame_samples);
		if (frame != current_frame) {
			_load_frame(frame);
		}
		const int used = int(in_sound - int64_t(frame) * frame_samples);
		const int count = int(MIN(int64_t(MIN(p_frames - done, frame_samples - used)), end - at));
		for (int i = 0; i < count; i++) {
			const int16_t *value = samples + (used + i) * channels;
			float left = value[0];
			float right = value[channels - 1];
			if (at + i < fade_in) {
				// The steps of 16-bit audio, as in a sound faded before it plays.
				const float gain = float(at + i) / float(fade_in);
				left = std::rint(left * gain);
				right = std::rint(right * gain);
			}
			p_buffer[done + i] = AudioFrame(left / 32767.0f, right / 32767.0f);
		}
		done += count;
		at += count;
	}

	position.set(at);
	for (int i = done; i < p_frames; i++) {
		p_buffer[i] = AudioFrame(0, 0);
	}
	return done;
}

int AudioStreamPlaybackMPEGFrames::mix(AudioFrame *p_buffer, float p_rate_scale, int p_frames) {
	int64_t wanted = wanted_position.load();
	if (wanted != NO_POSITION) {
		if (!_may_start(wanted)) {
			steps_waited++;
			for (int i = 0; i < p_frames; i++) {
				p_buffer[i] = AudioFrame(0, 0);
			}
			return p_frames;
		}
		wanted = wanted_position.exchange(NO_POSITION);
		// Not in start(), which runs on the thread that plays the sound: this decodes.
		position.set(wanted); // A mix that ran during the seek has overwritten it.
		begin_resample();
	}
	return AudioStreamPlaybackResampled::mix(p_buffer, p_rate_scale, p_frames);
}

float AudioStreamPlaybackMPEGFrames::get_stream_sampling_rate() {
	return mix_rate;
}

void AudioStreamPlaybackMPEGFrames::start(double p_from_pos) {
	loops.set(0);
	if (length == 0) {
		return;
	}
	active.set();
	seek(p_from_pos);
}

void AudioStreamPlaybackMPEGFrames::stop() {
	active.clear();
}

bool AudioStreamPlaybackMPEGFrames::is_playing() const {
	return active.is_set();
}

int AudioStreamPlaybackMPEGFrames::get_loop_count() const {
	return loops.get();
}

double AudioStreamPlaybackMPEGFrames::get_playback_position() const {
	return double(position.get()) / mix_rate;
}

void AudioStreamPlaybackMPEGFrames::seek(double p_time) {
	if (!active.is_set()) {
		return;
	}
	const int64_t end = loop ? fade_in + length : length;
	// Not a number and negative times are the start; what a double or the sound cannot hold is its end.
	int64_t at = p_time > 0 ? int64_t(MIN(p_time * mix_rate, 9e15)) : 0;
	if (at >= end) {
		// Past the end: a loop is where it would be by then, a sound played once at its last millisecond (as AudioStreamWAV).
		at = loop ? fade_in + (at - fade_in) % length : MAX(int64_t(0), end - mix_rate / 1000);
	}
	position.set(at);
	wanted_position.store(at);
}

void AudioStreamMPEGFrames::set_data(const Vector<uint8_t> &p_data) {
	Vector<uint32_t> frames;
	MpegFrameRun::Header format;
	int count = 0;
	if (p_data.size() <= UINT32_MAX) { // The offsets are 32 bits.
		count = MpegFrameRun::read(p_data.ptr(), p_data.size(), format, [&frames](size_t p_at, int p_bytes) { frames.push_back(uint32_t(p_at)); });
	}
	shared.unref();
	if (count == 0) {
		data.clear();
		offsets.clear();
		frame_samples = 0;
		ERR_FAIL_COND_MSG(!p_data.is_empty(), "The data is not a run of whole MPEG audio layer I or II frames of one format.");
		return;
	}
	data = p_data;
	offsets = frames;
	mix_rate = format.rate;
	channels = format.channels;
	frame_samples = format.samples;
	emit_changed();
}

Vector<uint8_t> AudioStreamMPEGFrames::get_data() const {
	return data;
}

void AudioStreamMPEGFrames::set_loop(bool p_enable) {
	loop = p_enable;
}

bool AudioStreamMPEGFrames::has_loop() const {
	return loop;
}

void AudioStreamMPEGFrames::set_fade_in_frames(int p_frames) {
	fade_in_frames = MAX(0, p_frames);
}

int AudioStreamMPEGFrames::get_fade_in_frames() const {
	return fade_in_frames;
}

void AudioStreamMPEGFrames::set_keep_decoded(bool p_enable) {
	keep_decoded = p_enable;
	if (!keep_decoded) {
		shared.unref();
	}
}

bool AudioStreamMPEGFrames::is_keeping_decoded() const {
	return keep_decoded;
}

bool AudioStreamMPEGFrames::is_valid_sound() const {
	return !offsets.is_empty();
}

int AudioStreamMPEGFrames::get_mix_rate() const {
	return mix_rate;
}

bool AudioStreamMPEGFrames::is_stereo() const {
	return channels == 2;
}

int64_t AudioStreamMPEGFrames::get_frame_count() const {
	return int64_t(offsets.size()) * frame_samples;
}

Ref<AudioStreamPlayback> AudioStreamMPEGFrames::instantiate_playback() {
	ERR_FAIL_COND_V_MSG(offsets.is_empty(), Ref<AudioStreamPlayback>(), "The stream has no sound: set its data first.");
	Ref<AudioStreamPlaybackMPEGFrames> playback;
	playback.instantiate();
	playback->data = data;
	playback->offsets = offsets;
	playback->mix_rate = mix_rate;
	playback->channels = channels;
	playback->frame_samples = frame_samples;
	playback->length = get_frame_count();
	playback->fade_in = fade_in_frames;
	playback->loop = loop;
	if (keep_decoded) {
		if (shared.is_null()) {
			shared = Ref<MPEGFramesDecoded>(memnew(MPEGFramesDecoded(offsets.size(), frame_samples * channels)));
		}
		playback->shared = shared;
	}
	return playback;
}

double AudioStreamMPEGFrames::get_length() const {
	return double(get_frame_count()) / mix_rate;
}

bool AudioStreamMPEGFrames::is_monophonic() const {
	return false;
}

void AudioStreamMPEGFrames::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_data", "data"), &AudioStreamMPEGFrames::set_data);
	ClassDB::bind_method(D_METHOD("get_data"), &AudioStreamMPEGFrames::get_data);
	ClassDB::bind_method(D_METHOD("set_loop", "enable"), &AudioStreamMPEGFrames::set_loop);
	ClassDB::bind_method(D_METHOD("has_loop"), &AudioStreamMPEGFrames::has_loop);
	ClassDB::bind_method(D_METHOD("set_fade_in_frames", "frames"), &AudioStreamMPEGFrames::set_fade_in_frames);
	ClassDB::bind_method(D_METHOD("get_fade_in_frames"), &AudioStreamMPEGFrames::get_fade_in_frames);
	ClassDB::bind_method(D_METHOD("set_keep_decoded", "enable"), &AudioStreamMPEGFrames::set_keep_decoded);
	ClassDB::bind_method(D_METHOD("is_keeping_decoded"), &AudioStreamMPEGFrames::is_keeping_decoded);
	ClassDB::bind_method(D_METHOD("is_valid_sound"), &AudioStreamMPEGFrames::is_valid_sound);
	ClassDB::bind_method(D_METHOD("get_mix_rate"), &AudioStreamMPEGFrames::get_mix_rate);
	ClassDB::bind_method(D_METHOD("is_stereo"), &AudioStreamMPEGFrames::is_stereo);
	ClassDB::bind_method(D_METHOD("get_frame_count"), &AudioStreamMPEGFrames::get_frame_count);

	ADD_PROPERTY(PropertyInfo(Variant::PACKED_BYTE_ARRAY, "data", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NO_EDITOR), "set_data", "get_data");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "loop"), "set_loop", "has_loop");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "fade_in_frames", PROPERTY_HINT_RANGE, "0,192000,1,or_greater"), "set_fade_in_frames", "get_fade_in_frames");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "keep_decoded"), "set_keep_decoded", "is_keeping_decoded");
}
