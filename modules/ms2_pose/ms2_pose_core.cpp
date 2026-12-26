/**************************************************************************/
/*  ms2_pose_core.cpp                                                     */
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

#include "ms2_pose_core.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ms2pose {

// ---------------------------------------------------------------------------------------------------------------- maths

struct Q {
	double x, y, z, w;
};

static inline Q operator*(const Q &a, const Q &b) {
	return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
		a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}
static inline Q scaled(const Q &a, double s) { return { a.x * s, a.y * s, a.z * s, a.w * s }; }
static inline Q sum(const Q &a, const Q &b) { return { a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w }; }
static inline Q inverse(const Q &a) { return { -a.x, -a.y, -a.z, a.w }; }
static inline double dot(const Q &a, const Q &b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
static inline Q unit(const Q &a) {
	double n = std::sqrt(dot(a, a));
	return n == 0 ? Q{ 0, 0, 0, 1 } : scaled(a, 1.0 / n);
}

// The rotation vector (half angle times axis) of a unit quaternion, and back.
static Q logarithm(const Q &a) {
	double s = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
	double k = s < 1e-9 ? 0.0 : std::atan2(s, a.w) / s;
	return { a.x * k, a.y * k, a.z * k, 0 };
}
static Q exponential(const Q &a) {
	double h = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
	if (h < 1e-9) {
		return { 0, 0, 0, 1 };
	}
	double k = std::sin(h) / h;
	return { a.x * k, a.y * k, a.z * k, std::cos(h) };
}

static Q slerp(const Q &a, Q b, double u) {
	double d = dot(a, b);
	if (d < 0) {
		b = scaled(b, -1);
		d = -d;
	}
	double wa = 1 - u, wb = u;
	double angle = std::acos(std::min(1.0, d));
	if (angle >= 1e-6) {
		double inv = 1.0 / std::sin(angle);
		wa = std::sin((1 - u) * angle) * inv;
		wb = std::sin(u * angle) * inv;
	}
	return unit(sum(scaled(a, wa), scaled(b, wb)));
}

static inline void turn(const float *q, const float *v, float *o) {
	float ux = 2 * (q[1] * v[2] - q[2] * v[1]), uy = 2 * (q[2] * v[0] - q[0] * v[2]), uz = 2 * (q[0] * v[1] - q[1] * v[0]);
	o[0] = v[0] + q[3] * ux + q[1] * uz - q[2] * uy;
	o[1] = v[1] + q[3] * uy + q[2] * ux - q[0] * uz;
	o[2] = v[2] + q[3] * uz + q[0] * uy - q[1] * ux;
}

static inline void turn_both(const float *a, const float *b, float *o) {
	float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
	float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
	float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
	float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
	float n = x * x + y * y + z * z + w * w;
	n = n > 0 ? 1.0f / std::sqrt(n) : 0.0f;
	o[0] = x * n;
	o[1] = y * n;
	o[2] = z * n;
	o[3] = n > 0 ? w * n : 1.0f;
}

// a child's pose in its parent, put into the parent's space
static inline void compose(const Pose &p, const Pose &c, Pose &o) {
	float at[3] = { c.t[0] * p.s, c.t[1] * p.s, c.t[2] * p.s }, moved[3];
	turn(p.q, at, moved);
	Pose r;
	turn_both(p.q, c.q, r.q);
	for (int k = 0; k < 3; k++) {
		r.t[k] = p.t[k] + moved[k];
	}
	r.s = p.s * c.s;
	o = r;
}

// --------------------------------------------------------------------------------------------------------------- curves

enum CurveKind : uint8_t {
	CURVE_NONE,
	CURVE_CONSTANT,
	CURVE_LINEAR, // keys, values blended (a rotation: turned) between two of them
	CURVE_HERMITE, // keys with a tangent out and a tangent in
	CURVE_SQUAD, // rotation keys with two control rotations each
	CURVE_EULER, // three angle curves, about x, then y, then z
	CURVE_SPLINE, // control points
	CURVE_SPLINE_SHORT, // control points as shorts, offset + half range * value / 32767
	CURVE_PATH, // a way through points, extra: which of the clip's
};

struct Curve {
	CurveKind kind = CURVE_NONE;
	uint8_t dim = 0;
	uint8_t spline = 0; // which of the clip's splines
	bool sorted = true; // the key times never go back
	int32_t count = 0; // keys or control points
	int32_t time = 0; // where the key times are in Clip::floats
	int32_t value = 0; // values (floats, or shorts for the short kind)
	int32_t extra = 0; // tangents: out then in, dim each a key; squad: both control rotations a key; euler: the curves
	float offset = 0, half = 0;
};

// The splines of a clip nearly all have the same number of control points over the same time: their weights are worked out once.
struct Spline {
	int32_t points;
	double begin, end;
};

struct Weights {
	int32_t first;
	float w[4];
};

struct Channel {
	int32_t bone;
	bool broken = false; // a key is not a number
	Curve t, r, s;
	int32_t rest = -1; // where a broken one's place at rest is in Clip::floats: position, rotation, scale
	int32_t clock = -1; // which of the clip's clocks its keys go by, -1: the clip's time
};

// How far along a curve through points something is over time, and which way it faces there.
struct Path {
	Curve place; // the points
	Curve share; // the part of the way done; without `even` the time at which `place` is read
	bool even = false; // the same length of the way for the same share
	bool facing = false;
	Q turned = { 0, 0, 0, 1 }; // from the direction of travel to the axis that points along it
	std::vector<double> reach; // the length of the way up to each point
};

struct Clock {
	double offset, scale, begin, end, limit;
	int32_t loop;

	// what is left of x after whole rounds of `span`: exact, so that the end of a round is never taken for its start
	static double round(double x, double span) {
		const double left = std::fmod(x, span);
		return left < 0 ? left + span : left;
	}

	double at(double t) const {
		double x = offset + scale * (limit > 0 ? std::min(t, limit) : t), span = end - begin;
		if (loop < 0) {
			return x;
		}
		if (span <= 1e-9) {
			return begin;
		}
		if (loop == LOOP_HOLD) {
			return std::min(end, std::max(begin, x));
		}
		if (loop == LOOP_REPEAT) {
			return begin + round(x - begin, span);
		}
		x = round(x, 2 * span);
		return begin + (x < span ? x : 2 * span - x);
	}
};

struct Clip {
	double duration = 0;
	int32_t loop = LOOP_REPEAT;
	std::vector<Channel> channels;
	std::vector<Curve> angles;
	std::vector<Spline> splines;
	std::vector<float> floats;
	std::vector<int16_t> shorts;
	std::vector<Path> paths;
	std::vector<Clock> clocks;
	uint64_t serial = 0; // no other clip ever has it: what a thread keeps of the last channel it asked for goes by it

	int64_t bytes() const {
		return int64_t(sizeof(Clip) + channels.capacity() * sizeof(Channel) + angles.capacity() * sizeof(Curve) + splines.capacity() * sizeof(Spline) + floats.capacity() * 4 + shorts.capacity() * 2 + paths.capacity() * sizeof(Path) + clocks.capacity() * sizeof(Clock));
	}
};

// The four cubic basis functions over an open uniform knot vector (the first and last three knots stand on the ends),
// by the recurrence of Cox and de Boor.
static void spline_weights(const Spline &s, double t, Weights &o) {
	const int spans = s.points - 3;
	double length = s.end - s.begin;
	double u = (t - s.begin) / (length == 0 ? 1.0 : length);
	u = std::isfinite(u) ? std::min(1.0, std::max(0.0, u)) : 0.0;
	double x = u * spans;
	int span = std::min(int(x), spans - 1);
	o.first = span;
	double left[4], right[4], n[4] = { 1, 0, 0, 0 };
	for (int d = 1; d <= 3; d++) {
		left[d] = x - std::max(0, span + 1 - d);
		right[d] = std::min(spans, span + d) - x;
		double carry = 0;
		for (int k = 0; k < d; k++) {
			double part = n[k] / (right[k + 1] + left[d - k]);
			n[k] = carry + right[k + 1] * part;
			carry = left[d - k] * part;
		}
		n[d] = carry;
	}
	for (int k = 0; k < 4; k++) {
		o.w[k] = float(n[k]);
	}
}

// The pair of keys around t; false at or before the first and at or after the last, whose value `at` then is.
static bool key_pair(const float *time, int n, bool sorted, double t, int &at, double &u) {
	if (n < 2 || t <= time[0]) {
		at = 0;
		return false;
	}
	if (t >= time[n - 1]) {
		at = n - 1;
		return false;
	}
	int i;
	if (sorted) {
		i = int(std::lower_bound(time + 1, time + n - 1, t, [](float a, double b) { return double(a) < b; }) - time) - 1;
	} else {
		for (i = 0; i < n - 1 && !(time[i] <= t && t <= time[i + 1]); i++) {
		}
		if (i == n - 1) {
			at = n - 1;
			return false;
		}
	}
	double a = time[i], span = double(time[i + 1]) - a;
	at = i;
	u = (t - a) / (span == 0 ? 1.0 : span);
	return true;
}

static void value_at(const Clip &c, const Curve &k, const Weights *w, double t, float *o) {
	const int dim = k.dim;
	switch (k.kind) {
		case CURVE_CONSTANT: {
			const float *v = &c.floats[k.value];
			for (int d = 0; d < dim; d++) {
				o[d] = v[d];
			}
		} break;
		case CURVE_LINEAR:
		case CURVE_HERMITE: {
			int i;
			double u;
			const float *v = &c.floats[k.value];
			if (!key_pair(&c.floats[k.time], k.count, k.sorted, t, i, u)) {
				for (int d = 0; d < dim; d++) {
					o[d] = v[i * dim + d];
				}
				break;
			}
			const float *a = v + i * dim, *b = a + dim;
			if (k.kind == CURVE_LINEAR) {
				for (int d = 0; d < dim; d++) {
					o[d] = float(a[d] * (1 - u) + b[d] * u);
				}
				break;
			}
			const float *out = &c.floats[k.extra] + i * 2 * dim, *in = out + 3 * dim;
			double u2 = u * u, u3 = u2 * u;
			double wb = 3 * u2 - 2 * u3, wa = 1 - wb, wo = u3 - 2 * u2 + u, wi = u3 - u2;
			for (int d = 0; d < dim; d++) {
				o[d] = float(wa * a[d] + wo * out[d] + wb * b[d] + wi * in[d]);
			}
		} break;
		case CURVE_SPLINE: {
			const Weights &b = w[k.spline];
			const float *p = &c.floats[k.value] + b.first * dim;
			for (int d = 0; d < dim; d++) {
				o[d] = b.w[0] * p[d] + b.w[1] * p[dim + d] + b.w[2] * p[2 * dim + d] + b.w[3] * p[3 * dim + d];
			}
		} break;
		case CURVE_SPLINE_SHORT: {
			const Weights &b = w[k.spline];
			const int16_t *p = &c.shorts[k.value] + b.first * dim;
			const float unit_step = k.half / 32767.0f;
			for (int d = 0; d < dim; d++) {
				o[d] = k.offset + unit_step * (b.w[0] * p[d] + b.w[1] * p[dim + d] + b.w[2] * p[2 * dim + d] + b.w[3] * p[3 * dim + d]);
			}
		} break;
		default:
			break;
	}
}

static inline Q load(const float *v) { return { v[0], v[1], v[2], v[3] }; }
static inline void store(const Q &q, float *o) {
	o[0] = float(q.x);
	o[1] = float(q.y);
	o[2] = float(q.z);
	o[3] = float(q.w);
}

static void rotation_at(const Clip &c, const Curve &k, const Weights *w, double t, float *o) {
	switch (k.kind) {
		case CURVE_LINEAR:
		case CURVE_SQUAD: {
			int i;
			double u;
			const float *v = &c.floats[k.value];
			if (!key_pair(&c.floats[k.time], k.count, k.sorted, t, i, u)) {
				store(unit(load(v + i * 4)), o);
				break;
			}
			Q q = slerp(load(v + i * 4), load(v + i * 4 + 4), u);
			if (k.kind == CURVE_SQUAD) {
				const float *e = &c.floats[k.extra] + i * 8;
				q = slerp(q, slerp(load(e), load(e + 12), u), 2 * u * (1 - u));
			}
			store(q, o);
		} break;
		case CURVE_EULER: {
			float angle[3] = {};
			for (int d = 0; d < 3; d++) {
				value_at(c, c.angles[k.extra + d], w, t, &angle[d]);
			}
			double hx = angle[0] * 0.5, hy = angle[1] * 0.5, hz = angle[2] * 0.5;
			store(unit(Q{ 0, 0, std::sin(hz), std::cos(hz) } * Q{ 0, std::sin(hy), 0, std::cos(hy) } * Q{ std::sin(hx), 0, 0, std::cos(hx) }), o);
		} break;
		default: {
			value_at(c, k, w, t, o);
			float n = o[0] * o[0] + o[1] * o[1] + o[2] * o[2] + o[3] * o[3];
			if (n > 0) {
				n = 1.0f / std::sqrt(n);
				for (int d = 0; d < 4; d++) {
					o[d] *= n;
				}
			} else if (n == 0) {
				o[3] = 1;
			}
		} break;
	}
}

// ---------------------------------------------------------------------------------------------------------------- paths

struct V {
	double x, y, z;
	double length() const { return std::sqrt(x * x + y * y + z * z); }
};

// Between two points: their place (order 0) or its first derivative by u (order 1).
static V along(const Clip &c, const Curve &k, int i, double u, int order) {
	const float *a = &c.floats[k.value] + i * 3, *b = a + 3;
	double wa, wb, wo = 0, wi = 0;
	if (k.kind != CURVE_HERMITE) {
		wb = order ? 1 : u;
		wa = order ? -1 : 1 - u;
	} else if (order) {
		wb = 6 * u * (1 - u);
		wa = -wb;
		wo = (3 * u - 4) * u + 1;
		wi = (3 * u - 2) * u;
	} else {
		wb = u * u * (3 - 2 * u);
		wa = 1 - wb;
		wo = u * (1 - u) * (1 - u);
		wi = u * u * (u - 1);
	}
	double v[3];
	const float *out = k.kind == CURVE_HERMITE ? &c.floats[k.extra] + i * 6 : a, *in = out + 9;
	for (int d = 0; d < 3; d++) {
		v[d] = wa * a[d] + wb * b[d];
		if (k.kind == CURVE_HERMITE) {
			v[d] += wo * out[d] + wi * in[d];
		}
	}
	return { v[0], v[1], v[2] };
}

// The length of the way from point i to u behind it, by Gauss' five point rule.
static double way(const Clip &c, const Curve &k, int i, double u) {
	static const double node[3] = { 0, 0.5384693101056831, 0.9061798459386640 };
	static const double weight[3] = { 0.5688888888888889, 0.4786286704993665, 0.2369268850561891 };
	double half = u / 2, all = weight[0] * along(c, k, i, half, 1).length();
	for (int j = 1; j < 3; j++) {
		all += weight[j] * (along(c, k, i, half * (1 - node[j]), 1).length() + along(c, k, i, half * (1 + node[j]), 1).length());
	}
	return all * half;
}

// Where on its way a path is at t: behind which point, and how far to the next.
static void find(const Clip &c, const Path &p, double t, int &i, double &u) {
	const int last = p.place.count - 2;
	float value;
	value_at(c, p.share, nullptr, t, &value);
	double share = value;
	if (!p.even) {
		if (!key_pair(&c.floats[p.place.time], p.place.count, p.place.sorted, share, i, u)) {
			u = i > 0 ? 1 : 0;
			i = i > 0 ? last : 0;
		}
		return;
	}
	if (share < 0 || share > 1) {
		// past an end it goes on from the other one
		share -= std::floor(share);
	}
	double to = share * p.reach.back();
	i = std::min(last, std::max(0, int(std::lower_bound(p.reach.begin(), p.reach.end(), to) - p.reach.begin()) - 1));
	double span = p.reach[i + 1] - p.reach[i];
	to -= p.reach[i];
	u = span > 0 ? std::min(1.0, to / span) : 0;
	// Newton's steps on the length, kept between the bounds found so far
	double low = 0, high = 1;
	for (int n = 0; n < 40 && span > 0; n++) {
		double off = way(c, p.place, i, u) - to;
		if (std::fabs(off) <= 1e-5) {
			break;
		}
		(off > 0 ? high : low) = u;
		double speed = along(c, p.place, i, u, 1).length(), next = speed > 0 ? u - off / speed : -1;
		u = next > low && next < high ? next : (low + high) / 2;
	}
}

static void path_place(const Clip &c, const Path &p, double t, float *o) {
	int i;
	double u;
	find(c, p, t, i, u);
	V v = along(c, p.place, i, u, 0);
	o[0] = float(v.x);
	o[1] = float(v.y);
	o[2] = float(v.z);
}

// Facing the way it goes with its side level: turned about z, then tipped.
static void path_facing(const Clip &c, const Path &p, double t, float *o) {
	int i;
	double u;
	find(c, p, t, i, u);
	V d = along(c, p.place, i, u, 1);
	double yaw = std::atan2(d.y, d.x) / 2, tip = -std::atan2(d.z, std::hypot(d.x, d.y)) / 2;
	store(unit(Q{ 0, 0, std::sin(yaw), std::cos(yaw) } * Q{ 0, std::sin(tip), 0, std::cos(tip) } * p.turned), o);
}

// --------------------------------------------------------------------------------------------------------------- models

struct Fill {
	std::vector<Pose> pose;
	std::vector<uint8_t> have;
};

struct Model {
	std::vector<BoneDesc> bones;
	std::vector<int32_t> order; // every parent before its children
	std::vector<EntryDesc> entries;
	std::unordered_map<std::string, int32_t> index;
	std::mutex lock; // the lists below, changed by whoever adds a clip
	std::vector<std::unique_ptr<Clip>> clips;
	std::vector<std::unique_ptr<Fill>> fills;
	std::atomic<const Fill *> fill{ nullptr };
	std::atomic<const Clip *> free{ nullptr };
};

int entry_count(const Model *model) { return int(model->entries.size()); }
const EntryDesc *entries_of(const Model *m) { return m->entries.data(); }
int bone_count(const Model *model) { return int(model->bones.size()); }

static Model *model_create(const BoneDesc *bones, int32_t bone_count, const char *names, const EntryDesc *entries, int32_t entry_count) {
	Model *m = new Model;
	m->bones.assign(bones, bones + bone_count);
	m->entries.assign(entries, entries + entry_count);
	for (int i = 0; i < bone_count; i++) {
		size_t n = strlen(names);
		m->index.emplace(std::string(names, n), i); // the first of a name
		names += n + 1;
	}
	std::vector<uint8_t> done(bone_count);
	std::vector<int32_t> chain;
	for (int i = 0; i < bone_count; i++) {
		chain.clear();
		for (int b = i; b >= 0 && b < bone_count && !done[b]; b = bones[b].parent) {
			done[b] = 1;
			chain.push_back(b);
		}
		m->order.insert(m->order.end(), chain.rbegin(), chain.rend());
	}
	auto f = std::make_unique<Fill>();
	f->pose.resize(bone_count);
	f->have.resize(bone_count);
	for (int i = 0; i < bone_count; i++) {
		memcpy(f->pose[i].t, bones[i].position, sizeof(float) * 3);
		memcpy(f->pose[i].q, bones[i].rotation, sizeof(float) * 4);
		f->pose[i].s = bones[i].scale;
	}
	m->fill = f.get();
	m->fills.push_back(std::move(f));
	return m;
}

static void model_free(Model *model) { delete model; }

// The bones a clip has keys for, at t, over `o`; what each has is or-ed into `mask`. With `only`, the bones marked there and no other.
static void apply(const Model *m, const Clip &c, double t, Pose *o, uint8_t *mask, const uint8_t *only = nullptr) {
	Weights few[8];
	std::vector<Weights> many;
	Weights *w = few;
	if (c.splines.size() > 8) {
		many.resize(c.splines.size());
		w = many.data();
	}
	for (size_t i = 0; i < c.splines.size(); i++) {
		spline_weights(c.splines[i], t, w[i]);
	}
	for (const Channel &ch : c.channels) {
		if (only && !only[ch.bone]) {
			continue;
		}
		Pose &p = o[ch.bone];
		if (ch.clock >= 0 || ch.t.kind == CURVE_PATH || ch.r.kind == CURVE_PATH) {
			// A controller's own time or way: the weights above are not its.
			const int i = int(&ch - c.channels.data()), has = clip_parts(&c, i);
			if (has & PART_T) {
				clip_part(&c, i, PART_T, t, p.t);
			}
			if (has & PART_R) {
				clip_part(&c, i, PART_R, t, p.q);
			}
			if (has & PART_S) {
				clip_part(&c, i, PART_S, t, &p.s);
			}
			if (mask) {
				mask[ch.bone] |= uint8_t(has);
			}
			continue;
		}
		uint8_t part = 0;
		if (ch.t.kind != CURVE_NONE) {
			value_at(c, ch.t, w, t, p.t);
			part |= PART_T;
		}
		if (ch.r.kind != CURVE_NONE) {
			rotation_at(c, ch.r, w, t, p.q);
			part |= PART_R;
		}
		if (ch.s.kind != CURVE_NONE) {
			value_at(c, ch.s, w, t, &p.s);
			part |= PART_S;
		}
		if (ch.broken) {
			// What hangs on a transform with a value that is no number is not drawn: scale 0 at its place at rest does the same.
			const BoneDesc &b = m->bones[ch.bone];
			float all = (part & PART_S) ? p.s : 0;
			for (int d = 0; d < 3 && (part & PART_T); d++) {
				all += p.t[d];
			}
			for (int d = 0; d < 4 && (part & PART_R); d++) {
				all += p.q[d];
			}
			if (!std::isfinite(all)) {
				memcpy(p.t, b.rest_position, sizeof(float) * 3);
				memcpy(p.q, b.rest_rotation, sizeof(float) * 4);
				p.s = 0;
			} else if (!(part & PART_S)) {
				p.s = b.scale;
			}
			part |= PART_S;
		}
		if (mask) {
			mask[ch.bone] |= part;
		}
	}
}

static double clip_time(const Play &p, double now) {
	double t = p.phase + p.rate * (now - p.start), d = p.clip->duration;
	if (!(d > 0) || !std::isfinite(t)) {
		return 0;
	}
	if (p.loop == LOOP_HOLD) {
		return std::min(d, std::max(0.0, t));
	}
	double pass = p.loop == LOOP_PING_PONG ? 2 * d : d;
	t = std::fmod(t, pass);
	if (t < 0) {
		t += pass;
	}
	return p.loop == LOOP_PING_PONG ? d - std::fabs(t - d) : t;
}

// Room for a pose's bones; kept by each thread.
static Pose *scratch(int which, size_t n) {
	thread_local std::vector<Pose> rooms[3];
	if (rooms[which].size() < n) {
		rooms[which].resize(n);
	}
	return rooms[which].data();
}

// The parts a clip has keys for, by bone; kept by each thread.
static uint8_t *part_scratch(int which, size_t n) {
	thread_local std::vector<uint8_t> rooms[3];
	rooms[which].assign(n, 0);
	return rooms[which].data();
}

// The pose under the clips' keys.
static const Pose *under(const State &s) { return s.held ? s.held : s.model->fill.load(std::memory_order_acquire)->pose.data(); }

// Each bone's pose in its parent; with `only`, of the bones marked there (the others' are not to be used).
static void locals(const State &s, double now, Pose *o, const uint8_t *only = nullptr) {
	const Model *m = s.model;
	const size_t nb = m->bones.size();
	const Pose *base = under(s);
	memcpy(o, base, nb * sizeof(Pose));
	const double w = s.prev.clip && s.fade_length > 0 ? std::max(0.0, (now - s.fade_start) / s.fade_length) : 1;
	if (!(w < 1)) {
		if (s.cur.clip) {
			apply(m, *s.cur.clip, clip_time(s.cur, now), o, nullptr, only);
		}
	} else {
		uint8_t *in = part_scratch(0, nb), *out = part_scratch(1, nb);
		if (s.cur.clip) {
			apply(m, *s.cur.clip, clip_time(s.cur, now), o, in, only);
		}
		Pose *a = scratch(1, nb);
		memcpy(a, base, nb * sizeof(Pose));
		apply(m, *s.prev.clip, clip_time(s.prev, now), a, out, only);
		// a part only one of the two has keys for is that one's alone: the weights are shared out among the clips that have
		// a value (NiPoseBlender::ComputeNormalizedWeights)
		for (size_t i = 0; i < nb; i++) {
			const uint8_t both = in[i] & out[i], old = out[i] & ~in[i];
			if (both & PART_T) {
				for (int d = 0; d < 3; d++) {
					o[i].t[d] = float(a[i].t[d] + (o[i].t[d] - a[i].t[d]) * w);
				}
			} else if (old & PART_T) {
				memcpy(o[i].t, a[i].t, sizeof(float) * 3);
			}
			if (both & PART_S) {
				o[i].s = float(a[i].s + (o[i].s - a[i].s) * w);
			} else if (old & PART_S) {
				o[i].s = a[i].s;
			}
			if (both & PART_R) {
				if (memcmp(a[i].q, o[i].q, sizeof(float) * 4) != 0) {
					store(slerp(load(a[i].q), load(o[i].q), w), o[i].q);
				}
			} else if (old & PART_R) {
				memcpy(o[i].q, a[i].q, sizeof(float) * 4);
			}
		}
	}
	if (const Clip *own = m->free.load(std::memory_order_acquire)) {
		Play p = { own, 0, s.free_start, 1, own->loop, 0 };
		apply(m, *own, clip_time(p, now), o, nullptr, only);
	}
}

static void leave(const State *s, double now, double seconds, Pose *o) {
	const Model *m = s->model;
	memcpy(o, under(*s), m->bones.size() * sizeof(Pose));
	if (s->prev.clip && s->fade_length > 0) {
		apply(m, *s->prev.clip, clip_time(s->prev, s->fade_start + s->fade_length), o, nullptr);
	}
	if (s->cur.clip) {
		Play p = s->cur;
		p.phase += seconds;
		apply(m, *p.clip, clip_time(p, now), o, nullptr);
	}
}

static void globals(const Model *m, const Pose *l, Pose *o) {
	for (int32_t b : m->order) {
		int p = m->bones[b].parent;
		if (p >= 0) {
			compose(o[p], l[b], o[b]);
		} else {
			o[b] = l[b];
		}
	}
}

// Keys far outside of any real clip can leave the range of a float on their way through the bones: such a bone is drawn as
// a point, as one with a key that is no number.
static inline void bounded(Pose &p) {
	if (!std::isfinite(p.q[0] + p.q[1] + p.q[2] + p.q[3] + p.t[0] + p.t[1] + p.t[2] + p.s)) {
		p = { { 0, 0, 0, 1 }, { 0, 0, 0 }, 0 };
	}
}

static void pose_bones(const State *s, double now, Pose *o) {
	const size_t nb = s->model->bones.size();
	Pose *l = scratch(0, nb);
	locals(*s, now, l);
	globals(s->model, l, o);
	for (size_t i = 0; i < nb; i++) {
		bounded(o[i]);
	}
}

static void pose_bone(const State *s, double now, int32_t bone, Pose *o) {
	const Model *m = s->model;
	Pose *l = scratch(0, m->bones.size());
	// a reader of one bone (a weapon in a hand) needs the keys of the few bones above it, not the whole body's
	uint8_t *chain = part_scratch(2, m->bones.size());
	for (int p = bone; p >= 0; p = m->bones[p].parent) {
		chain[p] = 1;
	}
	locals(*s, now, l, chain);
	Pose r = l[bone];
	for (int p = m->bones[bone].parent; p >= 0; p = m->bones[p].parent) {
		Pose up;
		compose(l[p], r, up);
		r = up;
	}
	bounded(r);
	*o = r;
}

static void clip_locals(const Model *m, const Clip *clip, double time, Pose *o, uint8_t *mask) { apply(m, *clip, time, o, mask); }

static void clip_fill(Model *m, const Clip *clip) {
	std::lock_guard<std::mutex> g(m->lock);
	const Fill *old = m->fill.load(std::memory_order_relaxed);
	size_t nb = m->bones.size();
	std::vector<Pose> at(old->pose);
	std::vector<uint8_t> mask(nb);
	apply(m, *clip, 0, at.data(), mask.data());
	std::unique_ptr<Fill> f;
	for (size_t i = 0; i < nb; i++) {
		uint8_t add = mask[i] & ~old->have[i];
		if (!add) {
			continue;
		}
		if (!f) {
			f = std::make_unique<Fill>(*old);
		}
		if (add & PART_T) {
			memcpy(f->pose[i].t, at[i].t, sizeof(float) * 3);
		}
		if (add & PART_R) {
			memcpy(f->pose[i].q, at[i].q, sizeof(float) * 4);
		}
		if (add & PART_S) {
			f->pose[i].s = at[i].s;
		}
		f->have[i] |= add;
	}
	if (f) {
		m->fill.store(f.get(), std::memory_order_release);
		m->fills.push_back(std::move(f)); // a pose may still be reading the one before
	}
}

static void clip_free(Model *m, const Clip *clip) { m->free.store(clip, std::memory_order_release); }

static inline void entry_pose(const Pose &g, const EntryDesc &e, Pose &o) {
	Pose bind;
	memcpy(bind.q, e.rotation, sizeof(bind.q));
	memcpy(bind.t, e.position, sizeof(bind.t));
	bind.s = e.scale;
	compose(g, bind, o);
}

const Pose *palette_of(const State *s, double now, const EntryDesc *entries, int32_t entry_count, float *o) {
	Pose *g = scratch(2, s->model->bones.size());
	pose_bones(s, now, g);
	for (int32_t i = 0; i < entry_count; i++, o += 8) {
		const EntryDesc &e = entries[i];
		if (size_t(e.bone) >= s->model->bones.size()) { // -1: an unused place
			continue;
		}
		Pose p;
		entry_pose(g[e.bone], e, p);
		bounded(p);
		for (int k = 0; k < 4; k++) {
			o[k] = p.q[k] * 0.5f + 0.5f;
		}
		o[4] = p.t[0];
		o[5] = p.t[1];
		o[6] = p.t[2];
		o[7] = p.s * 0.5f + 0.5f;
	}
	return g;
}

static void palette(const State *s, double now, float *o) { palette_of(s, now, s->model->entries.data(), int32_t(s->model->entries.size()), o); }

static void clip_bounds(const Model *m, const Clip *clip, const float *boxes, int32_t boxes_count, int32_t samples, float *o) {
	State s = {};
	s.model = const_cast<Model *>(m);
	s.cur = { clip, 0, 0, 1, LOOP_HOLD, 0 };
	for (int k = 0; k < 3; k++) {
		o[k] = 3.4e38f;
		o[k + 3] = -3.4e38f;
	}
	const size_t nb = m->bones.size();
	std::vector<Pose> g(nb);
	samples = std::max(1, samples);
	int n = std::min<int>(boxes_count, int(m->entries.size()));
	for (int i = 0; i < samples; i++) {
		pose_bones(&s, samples > 1 ? clip->duration * i / (samples - 1) : 0, g.data());
		for (int e = 0; e < n; e++) {
			const float *b = boxes + e * 6;
			if (b[0] > b[3] || size_t(m->entries[e].bone) >= nb) {
				continue;
			}
			Pose p;
			entry_pose(g[m->entries[e].bone], m->entries[e], p);
			// the turned box about its centre: its half size along each axis
			float c[3], h[3], at[3];
			for (int k = 0; k < 3; k++) {
				c[k] = (b[k] + b[k + 3]) * 0.5f * p.s;
				h[k] = (b[k + 3] - b[k]) * 0.5f * std::fabs(p.s);
			}
			turn(p.q, c, at);
			float x[3] = { h[0], 0, 0 }, y[3] = { 0, h[1], 0 }, z[3] = { 0, 0, h[2] }, rx[3], ry[3], rz[3];
			turn(p.q, x, rx);
			turn(p.q, y, ry);
			turn(p.q, z, rz);
			for (int k = 0; k < 3; k++) {
				float mid = at[k] + p.t[k], r = std::fabs(rx[k]) + std::fabs(ry[k]) + std::fabs(rz[k]);
				if (std::isfinite(mid + r)) {
					o[k] = std::min(o[k], mid - r);
					o[k + 3] = std::max(o[k + 3], mid + r);
				}
			}
		}
	}
}

// ---------------------------------------------------------------------------------------------------------- kf files

// The blocks of a kf file (format 20.5 and later). Every read is checked against the end: `bad` is set by one past it.
class Reader {
	const uint8_t *b;
	int64_t n;
	std::vector<std::string> types;
	int64_t type_at = 0, size_at = 0;
	std::vector<int64_t> blocks, strings;

public:
	bool bad = false;
	const char *why = "";
	Reader(const uint8_t *p_bytes, int64_t p_length) :
			b(p_bytes), n(p_length) {}

	bool fail(const char *reason) {
		if (!bad) {
			why = reason;
		}
		bad = true;
		return false;
	}
	template <typename T>
	T get(int64_t at) {
		T v = {};
		if (at < 0 || at + int64_t(sizeof(T)) > n) {
			fail("a read past the end");
			return v;
		}
		memcpy(&v, b + at, sizeof(T)); // both the files and every platform we build for are little-endian
		return v;
	}
	uint32_t u32(int64_t at) { return get<uint32_t>(at); }
	float f32(int64_t at) { return get<float>(at); }

	int count() const { return int(blocks.size()); }
	int64_t block(int i) const { return blocks[i]; }
	int64_t size(int i) { return u32(size_at + 4 * int64_t(i)); }
	const std::string &type(int i) {
		static const std::string none;
		size_t t = get<uint16_t>(type_at + 2 * int64_t(i)) & 0x7fff;
		return t < types.size() ? types[t] : none;
	}
	bool string(uint32_t i, std::string &o) {
		if (i >= strings.size()) {
			return false;
		}
		o.assign(reinterpret_cast<const char *>(b + strings[i] + 4), u32(strings[i]));
		return true;
	}

	bool header() {
		if (!b || n <= 0) {
			return fail("an empty file");
		}
		const void *line = memchr(b, '\n', size_t(n));
		if (!line) {
			return fail("no header line");
		}
		int64_t o = static_cast<const uint8_t *>(line) - b + 1;
		uint32_t version = u32(o);
		if (version < 0x14050002u) {
			return fail("a version before 20.5.0.2");
		}
		if (get<uint8_t>(o + 4) != 1) {
			return fail("not little endian");
		}
		o += 4 + 1 + 4;
		uint32_t nb = u32(o);
		o += 4;
		if (version >= 0x14090001u) {
			o += 4 + int64_t(u32(o));
		}
		uint32_t nt = get<uint16_t>(o);
		o += 2;
		if (bad || int64_t(nb) > n) {
			return fail("a header that does not fit");
		}
		for (uint32_t i = 0; i < nt && !bad; i++) {
			uint32_t len = u32(o);
			o += 4;
			if (o + int64_t(len) > n) {
				return fail("a header that does not fit");
			}
			// arguments of a type follow a byte 1
			std::string s(reinterpret_cast<const char *>(b + o), len);
			types.push_back(s.substr(0, s.find('\1')));
			o += len;
		}
		type_at = o;
		o += 2 * int64_t(nb);
		size_at = o;
		o += 4 * int64_t(nb);
		uint32_t ns = u32(o);
		o += 8;
		if (bad || int64_t(ns) > n) {
			return fail("a header that does not fit");
		}
		for (uint32_t i = 0; i < ns; i++) {
			strings.push_back(o);
			o += 4 + int64_t(u32(o));
			if (bad || o > n) {
				return fail("a header that does not fit");
			}
		}
		o += 4 + 4 * int64_t(u32(o));
		for (uint32_t i = 0; i < nb; i++) {
			blocks.push_back(o);
			o += size(int(i));
		}
		return !bad && o <= n ? true : fail("blocks that do not fit");
	}
};

struct Keys {
	std::vector<float> time, value; // value: w x y z for a rotation
	std::vector<double> out, in;
	std::vector<float> tcb; // tension, bias, continuity a key, as the file has them
	uint32_t kind = 0;
};

class ClipReader {
	Reader r;
	Clip &c;
	const Model *m;
	int64_t taken = 0, most; // bytes of keys read so far: blocks can be shared, but a damaged file could name one for ever

	const uint8_t *wanted = nullptr;

	bool take(int64_t bytes) {
		taken += bytes;
		return taken <= most || r.fail("more keys than the file holds");
	}

	// how much each difference to a neighbour adds to the tangents of a key (Kochanek and Bartels 1984), with the lengths
	// of the spans on both sides taken into account
	struct Tangent {
		double out_before, out_after, in_before, in_after;
	};
	static Tangent tangent_of(const Keys &k, int i) {
		int n = int(k.time.size());
		double t = k.tcb[3 * i], bias = k.tcb[3 * i + 1], cont = k.tcb[3 * i + 2];
		double before = i > 0 ? double(k.time[i]) - k.time[i - 1] : 0, after = i + 1 < n ? double(k.time[i + 1]) - k.time[i] : 0;
		double both = before + after;
		bool inner = i > 0 && i + 1 < n && both > 0;
		double out = (inner ? 2 * after / both : 1) * (1 - t) / 2, in = (inner ? 2 * before / both : 1) * (1 - t) / 2;
		return { out * (1 + cont) * (1 + bias), out * (1 - cont) * (1 - bias), in * (1 - cont) * (1 + bias), in * (1 + cont) * (1 - bias) };
	}

	int put(const std::vector<float> &v) {
		int at = int(c.floats.size());
		c.floats.insert(c.floats.end(), v.begin(), v.end());
		return at;
	}

	static bool rising(const std::vector<float> &t) {
		for (size_t i = 1; i < t.size(); i++) {
			if (!(t[i - 1] <= t[i])) {
				return false;
			}
		}
		return true;
	}

	// Number of keys, their kind, then a key: time, value, and tangents in and out (kind 2) or tension, bias, continuity (3).
	bool key_group(int64_t &at, int64_t end, int dim, Keys &k) {
		uint32_t n = r.u32(at);
		at += 4;
		if (n == 0 || r.bad) {
			return !r.bad;
		}
		k.kind = r.u32(at);
		at += 4;
		if (k.kind != 1 && k.kind != 2 && k.kind != 3 && k.kind != 5) {
			return r.fail("a key kind that is not known");
		}
		int64_t each = 4 + 4 * dim + (k.kind == 2 ? 8 * dim : 0) + (k.kind == 3 ? 12 : 0);
		if (int64_t(n) > (end - at) / each) {
			return r.fail("keys past their block");
		}
		for (uint32_t i = 0; i < n; i++) {
			k.time.push_back(r.f32(at));
			at += 4;
			for (int d = 0; d < dim; d++, at += 4) {
				k.value.push_back(r.f32(at));
			}
			if (k.kind == 2) {
				for (int d = 0; d < dim; d++, at += 4) {
					k.in.push_back(r.f32(at));
				}
				for (int d = 0; d < dim; d++, at += 4) {
					k.out.push_back(r.f32(at));
				}
			} else if (k.kind == 3) {
				for (int d = 0; d < 3; d++, at += 4) {
					k.tcb.push_back(r.f32(at));
				}
			}
		}
		if (k.kind == 3) {
			int count = int(n);
			for (int i = 0; i < count; i++) {
				Tangent t = tangent_of(k, i);
				for (int d = 0; d < dim; d++) {
					double here = k.value[i * dim + d];
					double before = here - k.value[std::max(0, i - 1) * dim + d], after = k.value[std::min(count - 1, i + 1) * dim + d] - here;
					k.out.push_back(t.out_before * before + t.out_after * after);
					k.in.push_back(t.in_before * before + t.in_after * after);
				}
			}
		}
		return !r.bad;
	}

	Curve curve_of(const Keys &k, int dim) {
		Curve o;
		o.dim = uint8_t(dim);
		o.count = int32_t(k.time.size());
		o.sorted = rising(k.time);
		o.kind = k.out.empty() ? CURVE_LINEAR : CURVE_HERMITE;
		if (o.count == 1) {
			o.kind = CURVE_CONSTANT;
		}
		o.time = put(k.time);
		o.value = put(k.value);
		if (o.kind == CURVE_HERMITE) {
			o.extra = int32_t(c.floats.size());
			for (int i = 0; i < o.count; i++) {
				for (int d = 0; d < dim; d++) {
					c.floats.push_back(float(k.out[i * dim + d]));
				}
				for (int d = 0; d < dim; d++) {
					c.floats.push_back(float(k.in[i * dim + d]));
				}
			}
		}
		return o;
	}

	Curve constant(const float *v, int dim) {
		Curve o;
		o.kind = CURVE_CONSTANT;
		o.dim = uint8_t(dim);
		o.count = 1;
		o.value = int32_t(c.floats.size());
		c.floats.insert(c.floats.end(), v, v + dim);
		return o;
	}

	Curve rotations(const Keys &k) {
		const int n = int(k.time.size());
		std::vector<Q> q(n);
		for (int i = 0; i < n; i++) {
			q[i] = { k.value[4 * i + 1], k.value[4 * i + 2], k.value[4 * i + 3], k.value[4 * i] };
		}
		Curve o;
		o.dim = 4;
		o.count = n;
		o.sorted = rising(k.time);
		o.kind = CURVE_LINEAR;
		o.time = put(k.time);
		if (k.kind == 2 || k.kind == 3) {
			// neighbours on the same side, so the differences are the short way round
			for (int i = 1; i < n; i++) {
				if (dot(q[i - 1], q[i]) < 0) {
					q[i] = scaled(q[i], -1);
				}
			}
			o.kind = CURVE_SQUAD;
			o.extra = int32_t(c.floats.size());
			for (int i = 0; i < n; i++) {
				if (k.kind == 2) {
					q[i].w = std::min(1.0, std::max(-1.0, q[i].w));
				}
			}
			for (int i = 0; i < n; i++) {
				Q back = inverse(q[i]);
				Q before = logarithm(inverse(q[std::max(0, i - 1)]) * q[i]), after = logarithm(back * q[std::min(n - 1, i + 1)]);
				Q a, b;
				if (k.kind == 3) {
					Tangent t = tangent_of(k, i);
					Q out = sum(scaled(before, t.out_before), scaled(after, t.out_after)), in = sum(scaled(before, t.in_before), scaled(after, t.in_after));
					a = q[i] * exponential(scaled(sum(out, scaled(after, -1)), 0.5));
					b = q[i] * exponential(scaled(sum(before, scaled(in, -1)), 0.5));
				} else {
					// the same control rotation on both sides, from both neighbours (Shoemake 1987)
					Q to_before = logarithm(back * q[std::max(0, i - 1)]);
					a = b = q[i] * exponential(scaled(sum(to_before, after), -0.25));
				}
				float v[8];
				store(a, v);
				store(b, v + 4);
				c.floats.insert(c.floats.end(), v, v + 8);
			}
		}
		o.value = int32_t(c.floats.size());
		for (int i = 0; i < n; i++) {
			float v[4];
			store(q[i], v);
			c.floats.insert(c.floats.end(), v, v + 4);
		}
		return o;
	}

	bool keyed(int block, bool t_on, bool r_on, bool s_on, Channel &ch) {
		if (block < 0) {
			return true;
		}
		if (block >= r.count() || (r.type(block) != "NiTransformData" && r.type(block) != "NiKeyframeData")) {
			return r.fail("keys in a block of another type");
		}
		int64_t at = r.block(block), end = at + r.size(block);
		if (!take(end - at)) {
			return false;
		}
		uint32_t n = r.u32(at);
		at += 4;
		if (n != 0) {
			uint32_t kind = r.u32(at);
			at += 4;
			if (kind == 4) {
				Keys k[3];
				for (int d = 0; d < 3; d++) {
					if (!key_group(at, end, 1, k[d])) {
						return false;
					}
				}
				if (r_on) {
					ch.r.kind = CURVE_EULER;
					ch.r.dim = 4;
					ch.r.count = 3;
					ch.r.extra = int32_t(c.angles.size());
					for (int d = 0; d < 3; d++) {
						const float zero = 0;
						Curve a = k[d].time.empty() ? constant(&zero, 1) : curve_of(k[d], 1);
						c.angles.push_back(a);
					}
				}
			} else {
				if (kind < 1 || kind > 5) {
					return r.fail("a rotation key kind that is not known");
				}
				int64_t each = kind == 3 ? 32 : 20;
				if (int64_t(n) > (end - at) / each) {
					return r.fail("keys past their block");
				}
				Keys k;
				k.kind = kind;
				for (uint32_t i = 0; i < n; i++, at += each) {
					k.time.push_back(r.f32(at));
					for (int d = 0; d < 4; d++) {
						k.value.push_back(r.f32(at + 4 + 4 * d));
					}
					for (int d = 0; d < 3 && kind == 3; d++) {
						k.tcb.push_back(r.f32(at + 20 + 4 * d));
					}
				}
				if (r_on) {
					ch.r = rotations(k);
				}
			}
		}
		Keys t, s;
		if (!key_group(at, end, 3, t) || !key_group(at, end, 1, s)) {
			return false;
		}
		if (at != end) {
			return r.fail("a key block of another size");
		}
		if (t_on && !t.time.empty()) {
			ch.t = curve_of(t, 3);
		}
		if (s_on && !s.time.empty()) {
			ch.s = curve_of(s, 1);
		}
		return true;
	}

	// a part's control points from its handle on; none for a part without a handle
	bool points(int64_t data, uint32_t floats, uint32_t shorts, bool is_short, uint32_t handle, int points, int dim, int spline, int64_t range_at, Curve &o) {
		if (handle == 0xffffu) {
			return true;
		}
		if (data < 0 || points < 4) {
			return r.fail("a spline without control points");
		}
		const int64_t n = int64_t(points) * dim;
		if (int64_t(handle) + n > (is_short ? shorts : floats)) {
			return r.fail("control points past their block");
		}
		if (!take(n * (is_short ? 2 : 4))) {
			return false;
		}
		o.kind = is_short ? CURVE_SPLINE_SHORT : CURVE_SPLINE;
		o.dim = uint8_t(dim);
		o.count = points;
		o.spline = uint8_t(spline);
		// a rotation is w x y z in the file
		auto from = [&](int64_t i) { return dim == 4 ? (i & ~int64_t(3)) + ((i + 1) & 3) : i; };
		if (is_short) {
			o.offset = r.f32(range_at);
			o.half = r.f32(range_at + 4);
			o.value = int32_t(c.shorts.size());
			int64_t at = data + 8 + 4 * int64_t(floats) + 2 * int64_t(handle);
			for (int64_t i = 0; i < n; i++) {
				c.shorts.push_back(r.get<int16_t>(at + 2 * from(i)));
			}
		} else {
			o.value = int32_t(c.floats.size());
			int64_t at = data + 4 + 4 * int64_t(handle);
			for (int64_t i = 0; i < n; i++) {
				c.floats.push_back(r.f32(at + 4 * from(i)));
			}
		}
		return !r.bad;
	}

	bool splined(int64_t p, bool is_short, bool t_on, bool r_on, bool s_on, Channel &ch) {
		double begin = r.f32(p), end = r.f32(p + 4);
		int32_t data = r.get<int32_t>(p + 8), basis = r.get<int32_t>(p + 12);
		uint32_t count = 0, floats = 0, shorts = 0;
		int64_t at = -1;
		if (basis >= 0) {
			if (basis >= r.count() || r.type(basis) != "NiBSplineBasisData" || r.size(basis) != 4) {
				return r.fail("a spline without its basis");
			}
			count = r.u32(r.block(basis));
		}
		if (data >= 0) {
			if (data >= r.count() || r.type(data) != "NiBSplineData") {
				return r.fail("a spline without its data");
			}
			at = r.block(data);
			int64_t size = r.size(data);
			floats = r.u32(at);
			if (int64_t(floats) > size / 4) {
				return r.fail("control points past their block");
			}
			shorts = r.u32(at + 4 + 4 * int64_t(floats));
			if (8 + 4 * int64_t(floats) + 2 * int64_t(shorts) != size) {
				return r.fail("a spline block of another size");
			}
		}
		if (count > 0xffffff) {
			return r.fail("control points past their block");
		}
		size_t sp = 0;
		for (; sp < c.splines.size(); sp++) {
			const Spline &s = c.splines[sp];
			if (s.points == int32_t(count) && s.begin == begin && s.end == end) {
				break;
			}
		}
		if (sp == c.splines.size() && count >= 4) {
			if (sp > 255) {
				return r.fail("more than 256 kinds of splines");
			}
			c.splines.push_back({ int32_t(count), begin, end });
		}
		int64_t handle = p + 48, range = p + 60;
		return (!t_on || points(at, floats, shorts, is_short, r.u32(handle), int(count), 3, int(sp), range, ch.t)) &&
				(!r_on || points(at, floats, shorts, is_short, r.u32(handle + 4), int(count), 4, int(sp), range + 8, ch.r)) &&
				(!s_on || points(at, floats, shorts, is_short, r.u32(handle + 8), int(count), 1, int(sp), range + 16, ch.s));
	}

	bool finite(const Curve &k) const {
		if (k.kind == CURVE_NONE) {
			return true;
		}
		if (k.kind == CURVE_SPLINE_SHORT) {
			return std::isfinite(k.offset + k.half);
		}
		if (k.kind == CURVE_PATH) {
			return finite(c.paths[k.extra].place) && finite(c.paths[k.extra].share);
		}
		if (k.kind == CURVE_EULER) {
			return finite(c.angles[k.extra]) && finite(c.angles[k.extra + 1]) && finite(c.angles[k.extra + 2]);
		}
		auto all = [&](int at, int n) {
			for (int i = 0; i < n; i++) {
				if (!std::isfinite(c.floats[at + i])) {
					return false;
				}
			}
			return true;
		};
		return all(k.value, k.count * k.dim) && (k.kind == CURVE_SPLINE || k.kind == CURVE_CONSTANT || all(k.time, k.count)) &&
				(k.kind != CURVE_HERMITE && k.kind != CURVE_SQUAD ? true : all(k.extra, k.count * k.dim * 2));
	}

	bool evaluator(int block, ClipInfo &info) {
		const std::string &type = r.type(block);
		const bool keys = type == "NiTransformEvaluator", spline = type == "NiBSplineTransformEvaluator", shorts = type == "NiBSplineCompTransformEvaluator";
		if (type == "NiTransformInterpolator" || type == "NiPathInterpolator") {
			return r.fail("an interpolator in a sequence");
		}
		if (!keys && !spline && !shorts) {
			return true; // materials, textures and particles: not a pose
		}
		if (r.size(block) != (keys ? 60 : shorts ? 108 : 84)) {
			return r.fail("an evaluator of another size");
		}
		int64_t at = r.block(block);
		// node name, property, controller, controller id, interpolator id, then which parts it drives
		bool t_on = r.get<uint8_t>(at + 20) != 0, r_on = r.get<uint8_t>(at + 21) != 0, s_on = r.get<uint8_t>(at + 22) != 0;
		std::string name;
		if (!r.string(r.u32(at), name)) {
			return !r.bad;
		}
		auto found = m->index.find(name);
		if (found == m->index.end() || !(wanted ? wanted[found->second] != 0 : m->bones[found->second].driven != 0)) {
			return true;
		}
		Channel ch;
		ch.bone = found->second;
		int64_t p = at + 24, value = keys ? p : p + 16;
		if (!(keys ? keyed(r.get<int32_t>(p + 32), t_on, r_on, s_on, ch) : splined(p, shorts, t_on, r_on, s_on, ch))) {
			return false;
		}
		add(ch, value, t_on, r_on, s_on, info);
		return !r.bad;
	}

	// A channel with the value its parts have without keys.
	void add(Channel &ch, int64_t value, bool t_on, bool r_on, bool s_on, ClipInfo &info) {
		if (ch.t.kind > CURVE_CONSTANT || ch.r.kind > CURVE_CONSTANT || ch.s.kind > CURVE_CONSTANT) {
			info.moving++;
		}
		// A driven part without keys holds one value; the largest float stands for none.
		const float none = 3.0e38f;
		float v[8];
		for (int i = 0; i < 8; i++) {
			v[i] = r.f32(value + 4 * i);
		}
		if (t_on && ch.t.kind == CURVE_NONE && std::fabs(v[0]) < none) {
			ch.t = constant(v, 3);
		}
		if (r_on && ch.r.kind == CURVE_NONE && std::fabs(v[3]) < none) {
			float q[4] = { v[4], v[5], v[6], v[3] };
			ch.r = constant(q, 4);
		}
		if (s_on && ch.s.kind == CURVE_NONE && std::fabs(v[7]) < none) {
			ch.s = constant(v + 7, 1);
		}
		put_channel(ch);
	}

	void put_channel(Channel &ch) {
		if (ch.t.kind == CURVE_NONE && ch.r.kind == CURVE_NONE && ch.s.kind == CURVE_NONE) {
			return;
		}
		ch.broken = !finite(ch.t) || !finite(ch.r) || !finite(ch.s);
		for (Channel &old : c.channels) {
			if (old.bone == ch.bone) {
				old = ch; // the last one of a node counts
				return;
			}
		}
		c.channels.push_back(ch);
	}

	// An NiPathInterpolator: flags, bank direction, largest bank angle, smoothing, the axis that follows, points, shares.
	bool path(int block, Channel &ch) {
		int64_t at = r.block(block);
		if (r.size(block) != 24) {
			return r.fail("a path of another size");
		}
		uint32_t flags = r.get<uint16_t>(at);
		int axis = r.get<int16_t>(at + 14);
		int32_t place = r.get<int32_t>(at + 16), share = r.get<int32_t>(at + 20);
		const uint32_t flips = 0x4, banks = 0x8, even = 0x10, follows = 0x20, backwards = 0x40;
		if (place < 0 || share < 0) {
			return true;
		}
		if (place >= r.count() || r.type(place) != "NiPosData" || share >= r.count() || r.type(share) != "NiFloatData") {
			return r.fail("a path without its points");
		}
		if ((flags & follows) && (flags & (flips | banks))) {
			return r.fail("a path that banks");
		}
		Keys points, shares;
		int64_t p = r.block(place), s = r.block(share), p_end = p + r.size(place), s_end = s + r.size(share);
		if (!take(p_end - p + s_end - s) || !key_group(p, p_end, 3, points) || !key_group(s, s_end, 1, shares)) {
			return false;
		}
		if (points.time.size() < 2 || points.kind == 5 || shares.time.empty()) {
			return true;
		}
		Path o;
		o.place = curve_of(points, 3);
		o.share = curve_of(shares, 1);
		o.even = (flags & even) != 0;
		o.facing = (flags & follows) != 0;
		o.reach.push_back(0);
		for (int i = 0; i + 1 < o.place.count; i++) {
			o.reach.push_back(o.reach.back() + way(c, o.place, i, 1));
		}
		// a quarter about z or y brings the second or third axis onto the first, a half about z turns it round
		const double q = std::sqrt(0.5);
		if (flags & backwards) {
			o.turned = o.turned * Q{ 0, 0, 1, 0 };
		}
		if (axis == 1) {
			o.turned = o.turned * Q{ 0, 0, -q, q };
		} else if (axis == 2) {
			o.turned = o.turned * Q{ 0, q, 0, q };
		}
		ch.t.kind = CURVE_PATH;
		ch.t.dim = 3;
		ch.t.extra = int32_t(c.paths.size());
		if (o.facing) {
			ch.r = ch.t;
			ch.r.dim = 4;
		}
		c.paths.push_back(std::move(o));
		return !r.bad;
	}

	void done() {
		// a clip that is asked channel by channel has no model at hand
		for (Channel &ch : c.channels) {
			if (ch.broken) {
				const BoneDesc &b = m->bones[ch.bone];
				ch.rest = int32_t(c.floats.size());
				c.floats.insert(c.floats.end(), b.rest_position, b.rest_position + 3);
				c.floats.insert(c.floats.end(), b.rest_rotation, b.rest_rotation + 4);
				c.floats.push_back(b.scale);
			}
		}
		c.channels.shrink_to_fit();
		c.floats.shrink_to_fit();
		c.shorts.shrink_to_fit();
		c.angles.shrink_to_fit();
	}

	static bool same_ignoring_case(const std::string &a, const char *b) {
		size_t n = strlen(b);
		if (a.size() != n) {
			return false;
		}
		for (size_t i = 0; i < n; i++) {
			auto low = [](char x) { return x >= 'A' && x <= 'Z' ? char(x + 32) : x; };
			if (low(a[i]) != low(b[i])) {
				return false;
			}
		}
		return true;
	}

public:
	ClipReader(const uint8_t *bytes, int64_t length, const Model *p_model, Clip &p_clip, const uint8_t *p_wanted = nullptr) :
			r(bytes, length), c(p_clip), m(p_model), most(length * 16), wanted(p_wanted) {}

	const char *why() const { return r.why; }

	bool read(const char *sequence, ClipInfo &info) {
		if (!r.header()) {
			return false;
		}
		int exact = -1, near = -1, first = -1;
		for (int i = 0; i < r.count() && exact < 0; i++) {
			if (r.type(i) != "NiSequenceData") {
				continue;
			}
			first = first < 0 ? i : first;
			std::string name;
			if (sequence && *sequence && r.string(r.u32(r.block(i)), name)) {
				if (name == sequence) {
					exact = i;
				} else if (near < 0 && same_ignoring_case(name, sequence)) {
					near = i;
				}
			}
		}
		int seq = exact >= 0 ? exact : near >= 0 ? near : first;
		if (seq < 0) {
			return r.fail("no sequence");
		}
		int64_t at = r.block(seq);
		uint32_t n = r.u32(at + 4);
		if (int64_t(n) > r.size(seq) / 4 || 32 + 4 * int64_t(n) != r.size(seq)) {
			return r.fail("a sequence of another size");
		}
		int64_t rest = at + 8 + 4 * int64_t(n);
		c.duration = r.f32(rest + 4);
		if (!std::isfinite(c.duration)) {
			c.duration = 0; // a still pose
		}
		uint32_t cycle = r.u32(rest + 8);
		c.loop = cycle == 0 ? LOOP_REPEAT : cycle == 1 ? LOOP_PING_PONG : LOOP_HOLD;
		for (uint32_t i = 0; i < n; i++) {
			int32_t e = r.get<int32_t>(at + 8 + 4 * int64_t(i));
			if (e < 0) {
				continue;
			}
			if (e >= r.count()) {
				return r.fail("an evaluator that is not there");
			}
			if (!evaluator(e, info)) {
				return false;
			}
		}
		done();
		return !r.bad;
	}

	bool controllers(const Controller *list, int count, ClipInfo &info) {
		if (!r.header()) {
			return false;
		}
		for (int i = 0; i < count; i++) {
			const Controller &a = list[i];
			if (a.bone < 0 || size_t(a.bone) >= m->bones.size() || a.interpolator < 0 || a.interpolator >= r.count()) {
				return r.fail("a controller of nothing");
			}
			const std::string &type = r.type(a.interpolator);
			int64_t at = r.block(a.interpolator);
			Channel ch;
			ch.bone = a.bone;
			if (a.loop >= 0 || a.offset != 0 || a.scale != 1 || a.limit > 0) {
				ch.clock = int32_t(c.clocks.size());
				c.clocks.push_back({ a.offset, a.scale, a.begin, a.end, a.limit, a.loop });
			}
			if (type == "NiPathInterpolator") {
				if (!path(a.interpolator, ch)) {
					return false;
				}
				info.moving += ch.t.kind != CURVE_NONE;
				put_channel(ch);
			} else if (type == "NiTransformInterpolator") {
				if (r.size(a.interpolator) != 36) {
					return r.fail("an interpolator of another size");
				}
				if (!keyed(r.get<int32_t>(at + 32), true, true, true, ch)) {
					return false;
				}
				add(ch, at, true, true, true, info);
			} else {
				return r.fail("an interpolator that is not known");
			}
		}
		done();
		return !r.bad;
	}
};

static uint64_t next_serial() {
	static std::atomic<uint64_t> serials{ 0 };
	return ++serials;
}

static const Clip *keep(Model *m, std::unique_ptr<Clip> c) {
	c->serial = next_serial();
	const Clip *o = c.get();
	std::lock_guard<std::mutex> g(m->lock);
	m->clips.push_back(std::move(c));
	return o;
}

template <typename F>
static const Clip *clip_of(Model *model, const uint8_t *bytes, int64_t length, ClipInfo *info, char *error, int32_t error_size, F read) {
	auto c = std::make_unique<Clip>();
	ClipReader r(bytes, length > INT32_MAX ? 0 : length, model, *c);
	ClipInfo i = {};
	if (!read(r, *c, i)) {
		if (error && error_size > 0) {
			snprintf(error, size_t(error_size), "%s", r.why());
		}
		return nullptr;
	}
	i.duration = c->duration;
	i.loop = c->loop;
	i.channels = int32_t(c->channels.size());
	i.bytes = c->bytes();
	if (info) {
		*info = i;
	}
	return keep(model, std::move(c));
}

static const Clip *clip_read(Model *model, const uint8_t *bytes, int64_t length, const char *sequence, ClipInfo *info, char *error, int32_t error_size) {
	return clip_of(model, bytes, length, info, error, error_size, [&](ClipReader &r, Clip &, ClipInfo &i) { return r.read(sequence, i); });
}

static const Clip *clip_own(Model *model, const uint8_t *bytes, int64_t length, const Controller *controllers, int32_t count, double duration, int32_t loop, ClipInfo *info, char *error, int32_t error_size) {
	return clip_of(model, bytes, length, info, error, error_size, [&](ClipReader &r, Clip &c, ClipInfo &i) {
		c.duration = duration;
		c.loop = loop;
		return r.controllers(controllers, count, i);
	});
}

template <typename F>
static const Clip *load_alone(Clip *clip, ClipInfo *info, char *error, int32_t error_size, ClipReader &r, F read) {
	std::unique_ptr<Clip> c(clip);
	ClipInfo i = {};
	if (!read(i)) {
		if (error && error_size > 0) {
			snprintf(error, size_t(error_size), "%s", r.why());
		}
		return nullptr;
	}
	c->serial = next_serial();
	i.duration = c->duration;
	i.loop = c->loop;
	i.channels = int32_t(c->channels.size());
	i.bytes = c->bytes();
	if (info) {
		*info = i;
	}
	return c.release();
}

const Clip *clip_load(const Model *model, const uint8_t *wanted, const uint8_t *bytes, int64_t length, const char *sequence, ClipInfo *info, char *error, int32_t error_size) {
	Clip *c = new Clip;
	ClipReader r(bytes, length > INT32_MAX ? 0 : length, model, *c, wanted);
	return load_alone(c, info, error, error_size, r, [&](ClipInfo &i) { return r.read(sequence, i); });
}

const Clip *clip_controllers(const Model *model, const uint8_t *bytes, int64_t length, const Controller *controllers, int32_t count, ClipInfo *info, char *error, int32_t error_size) {
	Clip *c = new Clip;
	ClipReader r(bytes, length > INT32_MAX ? 0 : length, model, *c);
	return load_alone(c, info, error, error_size, r, [&](ClipInfo &i) { return r.controllers(controllers, count, i); });
}

void clip_delete(const Clip *clip) { delete clip; }
int clip_channels(const Clip *clip) { return int(clip->channels.size()); }
int clip_bone(const Clip *clip, int channel) { return clip->channels[channel].bone; }

int clip_parts(const Clip *clip, int channel) {
	const Channel &ch = clip->channels[channel];
	return (ch.t.kind != CURVE_NONE ? PART_T : 0) | (ch.r.kind != CURVE_NONE ? PART_R : 0) | (ch.s.kind != CURVE_NONE || ch.broken ? PART_S : 0);
}

static void part_at(const Clip &c, const Curve &k, bool rotation, double t, float *o) {
	if (k.kind == CURVE_PATH) {
		(rotation ? path_facing : path_place)(c, c.paths[k.extra], t, o);
		return;
	}
	const Weights *w = nullptr;
	if (k.kind == CURVE_SPLINE || k.kind == CURVE_SPLINE_SHORT) {
		// A body asks for all its channels at one time, one after another, and most of them share a spline.
		thread_local struct {
			uint64_t serial = 0;
			double t = 0;
			int spline = 0;
			Weights w = {};
		} last;
		if (last.serial != c.serial || last.t != t || last.spline != k.spline) {
			spline_weights(c.splines[k.spline], t, last.w);
			last.serial = c.serial;
			last.t = t;
			last.spline = k.spline;
		}
		w = &last.w - k.spline;
	}
	if (rotation) {
		rotation_at(c, k, w, t, o);
	} else {
		value_at(c, k, w, t, o);
	}
}

void clip_part(const Clip *clip, int channel, Part part, double time, float *out) {
	const Clip &c = *clip;
	const Channel &ch = c.channels[channel];
	double t = ch.clock >= 0 ? c.clocks[ch.clock].at(time) : time;
	if (ch.broken) {
		// as in apply()
		float all[8] = {};
		if (ch.t.kind != CURVE_NONE) {
			part_at(c, ch.t, false, t, all);
		}
		if (ch.r.kind != CURVE_NONE) {
			part_at(c, ch.r, true, t, all + 3);
		}
		if (ch.s.kind != CURVE_NONE) {
			part_at(c, ch.s, false, t, all + 7);
		}
		float whole = 0;
		for (float v : all) {
			whole += v;
		}
		const float *rest = &c.floats[ch.rest];
		if (!std::isfinite(whole)) {
			if (part == PART_S) {
				out[0] = 0;
			} else {
				memcpy(out, part == PART_T ? rest : rest + 3, sizeof(float) * (part == PART_T ? 3 : 4));
			}
			return;
		}
		if (part == PART_S && ch.s.kind == CURVE_NONE) {
			out[0] = rest[7];
			return;
		}
	}
	part_at(c, part == PART_T ? ch.t : part == PART_R ? ch.r : ch.s, part == PART_R, t, out);
}

const Api *api() {
	static const Api a = { 3, int32_t(sizeof(State)), model_create, model_free, clip_read, clip_own, clip_fill, clip_free, pose_bones, pose_bone, clip_locals, clip_bounds, palette, leave };
	return &a;
}

} // namespace ms2pose

#ifdef MS2_POSE_ALONE
extern "C" __attribute__((visibility("default"))) const ms2pose::Api *ms2_pose_api() { return ms2pose::api(); }
#endif
