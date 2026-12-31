/**************************************************************************/
/*  audio_stream_mpeg_frames.h                                            */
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

#include "core/os/spin_lock.h"
#include "core/templates/safe_refcount.h"
#include "scene/resources/audio/audio_stream.h"

#include <thirdparty/dr_libs/dr_mp3.h>

#include <atomic>
#include <cmath>

class AudioStreamMPEGFrames;

// The decoded samples of a short sound, shared by its voices. The voice that gets to a frame first decodes it.
class MPEGFramesDecoded : public RefCounted {
	GDSOFTCLASS(MPEGFramesDecoded, RefCounted);

	enum State {
		STATE_NONE,
		STATE_BEING_DECODED,
		STATE_READY,
	};

	std::atomic<uint8_t> *states = nullptr;
	int16_t *samples = nullptr;
	int frame_values = 0;

public:
	// The frame's samples, null as long as they are not there.
	const int16_t *get_frame(int p_frame) const {
		return states[p_frame].load(std::memory_order_acquire) == STATE_READY ? samples + int64_t(p_frame) * frame_values : nullptr;
	}
	void keep_frame(int p_frame, const int16_t *p_samples);

	MPEGFramesDecoded(int p_frames, int p_frame_values);
	~MPEGFramesDecoded();
};

// A limit on what the voices that start in one mix step decode together. Many sounds that start at once would otherwise
// decode a frame each in that step, which on a phone can take longer than the step lasts. The rest start a step later, before
// the voices that come in that step.
class MPEGFramesStarts {
	// A voice that has waited this long starts in any case, so one mixed outside the server's steps is not held for ever.
	static constexpr int MAX_STEPS_WAITED = 8;

	static inline SpinLock lock;
	static inline uint64_t step = 0;
	static inline int decoded = 0; // In this step.
	static inline int waiting = 0; // Decodes of the voices put off in the step before that have not come up yet.
	static inline int put_off = 0; // Decodes put off to the next step.

public:
	static inline std::atomic<int> max_decodes = 0; // 0: no limit.

	// Whether a voice may start in this step. p_waited is the number of steps it was put off.
	static bool may_start(uint64_t p_step, int p_decodes, int p_waited);
};

// One voice. It gets a frame of the sound at a time, on the thread that mixes, when the mix reaches it.
class AudioStreamPlaybackMPEGFrames : public AudioStreamPlaybackResampled {
	GDCLASS(AudioStreamPlaybackMPEGFrames, AudioStreamPlaybackResampled);

	friend class AudioStreamMPEGFrames;

	static constexpr int MAX_FRAME_SAMPLES = 1152;
	// Layers I and II take nothing from earlier frames but the synthesis filter's last 16 steps (a layer I frame runs 12, a
	// layer II frame 36), so two frames decoded and dropped put the decoder where a run from the start has it.
	static constexpr int WARM_UP_FRAMES = 2;

	// The sound as it was when the voice was made. Both vectors share the stream's memory.
	Vector<uint8_t> data;
	Vector<uint32_t> offsets;
	Ref<MPEGFramesDecoded> shared; // Null: each voice decodes for itself.
	int mix_rate = 44100;
	int channels = 1;
	int frame_samples = 0;
	int64_t length = 0;
	int64_t fade_in = 0;
	bool loop = false;

	// Only the mixing thread uses these.
	drmp3dec decoder;
	int decoder_frame = -1; // The frame the decoder is ready to go on with.
	int16_t own_samples[MAX_FRAME_SAMPLES * 2];
	const int16_t *samples = nullptr; // Of current_frame, in own_samples or shared.
	int current_frame = -1;

	SafeNumeric<int64_t> position;
	static constexpr int64_t NO_POSITION = -1;
	std::atomic<int64_t> wanted_position = NO_POSITION; // Where a start or a seek goes to. The mixing thread goes there.
	int steps_waited = 0; // Only the mixing thread uses it.
	SafeNumeric<uint32_t> loops;
	SafeFlag active;

	bool _may_start(int64_t p_position) const;
	void _decode(int p_frame);
	void _load_frame(int p_frame);

protected:
	virtual int _mix_internal(AudioFrame *p_buffer, int p_frames) override;
	virtual float get_stream_sampling_rate() override;

public:
	virtual void start(double p_from_pos = 0.0) override;
	virtual void stop() override;
	virtual bool is_playing() const override;
	virtual int get_loop_count() const override;
	virtual double get_playback_position() const override;
	virtual void seek(double p_time) override;
	virtual int mix(AudioFrame *p_buffer, float p_rate_scale, int p_frames) override;
};

// A sound held as MPEG audio layer I or II frames, one after another, as sound banks hold them. The bytes stay compressed.
class AudioStreamMPEGFrames : public AudioStream {
	GDCLASS(AudioStreamMPEGFrames, AudioStream);
	OBJ_SAVE_TYPE(AudioStream);

	Vector<uint8_t> data;
	Vector<uint32_t> offsets;
	int mix_rate = 44100;
	int channels = 1;
	int frame_samples = 0;
	int fade_in_frames = 0;
	bool loop = false;
	bool keep_decoded = false;
	Ref<MPEGFramesDecoded> shared;

protected:
	static void _bind_methods();

public:
	void set_data(const Vector<uint8_t> &p_data);
	Vector<uint8_t> get_data() const;

	void set_loop(bool p_enable);
	virtual bool has_loop() const override;

	void set_fade_in_frames(int p_frames);
	int get_fade_in_frames() const;

	void set_keep_decoded(bool p_enable);
	bool is_keeping_decoded() const;

	bool is_valid_sound() const;
	int get_mix_rate() const;
	bool is_stereo() const;
	int64_t get_frame_count() const;

	virtual Ref<AudioStreamPlayback> instantiate_playback() override;
	virtual double get_length() const override;
	virtual bool is_monophonic() const override;
};
