/**************************************************************************/
/*  ms2_capsule_cast.h                                                    */
/**************************************************************************/
/* Exact cast of a capsule against triangles, boxes and capsules.         */
/* Part of MS2Godot; same licence as the engine it is built into.         */
/**************************************************************************/

#pragma once

#include <math.h>
#include <stdint.h>

// A capsule that moves along a line first touches a convex shape where its centre meets that shape grown by the capsule's
// own segment and radius (their Minkowski sum). The surface of the grown shape is made of few pieces: the shape's faces
// pushed out by the radius (one copy for each end of the segment), each edge drawn along the segment and pushed out, a
// cylinder round each edge (again for each end), a cylinder along the segment at each corner, and a ball at each corner and
// end. The cast is a ray against those pieces, each in closed form, and the nearest wins. Pieces that lie inside the grown
// shape do no harm: a ray from outside never meets them first.
//
// Everything is relative to the capsule's centre at the start of the cast, in doubles, so the distance from the world's
// origin costs no precision. No engine types here: the file builds alone for its test.

namespace ms2cast {

struct V {
	double x = 0, y = 0, z = 0;
	V operator+(const V &o) const { return { x + o.x, y + o.y, z + o.z }; }
	V operator-(const V &o) const { return { x - o.x, y - o.y, z - o.z }; }
	V operator*(double s) const { return { x * s, y * s, z * s }; }
	V operator-() const { return { -x, -y, -z }; }
	double dot(const V &o) const { return x * o.x + y * o.y + z * o.z; }
	V cross(const V &o) const { return { y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x }; }
	double len2() const { return dot(*this); }
};

// The width of the end of a way (Cast::end).
constexpr double AT_END = 1e-4;

// The moving capsule: its segment runs from -half to +half round the origin; dir has length 1.
struct Cast {
	V half;
	double radius = 0;
	V dir;
	double length = 0;

	// A touch at the very end of the way is none, as in the controllers this serves: a body whose fall ends exactly at the floor's
	// skin has not landed yet. A little earlier, for the rounding of the world's floats.
	double end() const { return length - AT_END; }
};

// The nearest touch so far. normal points from the shape to the capsule.
struct Touch {
	double t = 0;
	V normal;
	bool hit = false;
};

// A round piece passed at less than this (dir . normal) is grazed, not met: the way goes no deeper than radius * GRAZE^2 / 2,
// about 1e-5 of the game's units, and comes out again.
constexpr double GRAZE = 1e-3;

// A cast that starts no deeper than this in a shape is taken as touching it: it is stopped at once where it goes further in,
// and is free otherwise. Positions are floats, so a capsule that rests on a surface may lie a rounding step inside it.
constexpr double SHALLOW = 0.01;

inline double clamp01(double v) {
	return v < 0 ? 0 : (v > 1 ? 1 : v);
}

class Caster {
	const Cast &c;
	double r; // the capsule's radius and the shape's own
	Touch &best;

	void take(double p_t, const V &p_normal) {
		if (p_t >= 0 && p_t <= c.end() && (!best.hit || p_t < best.t)) {
			best.t = p_t;
			best.normal = p_normal;
			best.hit = true;
		}
	}

public:
	Caster(const Cast &p_cast, double p_grow, Touch &r_best) :
			c(p_cast), r(p_cast.radius + p_grow), best(r_best) {}

	// A flat piece a + u*s + v*t with the unit normal p_n, s and t in 0..1 (and s + t <= 1 for a triangle), met by the end of
	// the segment that leads against it (either, where the segment lies along it). p_n opposes dir. True on a touch: it lies
	// on the outside of the grown shape then, so no other piece of this shape is met before it.
	bool face(const V &p_a, const V &p_u, const V &p_v, const V &p_n, bool p_triangle) {
		double rate = c.dir.dot(p_n);
		if (rate > -1e-12) {
			return false;
		}
		double uu = p_u.len2(), uv = p_u.dot(p_v), vv = p_v.len2();
		double det = uu * vv - uv * uv;
		if (det <= 0) {
			return false;
		}
		double hn = c.half.dot(p_n);
		bool along = fabs(hn) < 1e-9;
		for (int i = 0; i < (along ? 2 : 1); i++) {
			V e = (along ? i == 0 : hn > 0) ? -c.half : c.half;
			double t = (r - p_n.dot(e - p_a)) / rate;
			if (t < 0 || t > c.end()) {
				continue;
			}
			V q = e + c.dir * t - p_n * r - p_a;
			double qu = q.dot(p_u), qv = q.dot(p_v);
			double s = (qu * vv - qv * uv) / det, w = (qv * uu - qu * uv) / det;
			if (s >= 0 && w >= 0 && (p_triangle ? s + w <= 1 : (s <= 1 && w <= 1))) {
				take(t, p_n);
				return true;
			}
		}
		return false;
	}

	// The edge a .. a + u against the capsule's side, and against the ball at each of its ends.
	void edge(const V &p_a, const V &p_u) {
		V m = p_u.cross(c.half);
		double uu = p_u.len2(), hh = c.half.len2();
		double m2 = m.len2();
		if (m2 > 1e-18 * uu * hh) {
			m = m * (1 / sqrt(m2));
			double rate = c.dir.dot(m);
			if (rate > 0) {
				m = -m;
				rate = -rate;
			}
			if (rate < -1e-12) {
				double t = (r + m.dot(p_a)) / rate;
				if (t >= 0 && t <= c.end() && !(best.hit && t >= best.t)) {
					// dir * t + half * k - m * r = a + u * s
					V q = c.dir * t - m * r - p_a;
					double uh = p_u.dot(c.half), qu = q.dot(p_u), qh = q.dot(c.half);
					double det = uu * hh - uh * uh;
					double s = (qu * hh - qh * uh) / det, k = (qu * uh - qh * uu) / det;
					if (s >= 0 && s <= 1 && k >= -1 && k <= 1) {
						take(t, m);
					}
				}
			}
		}
		for (int i = 0; i < 2; i++) {
			tube((i ? c.half : -c.half) - p_a, p_u, 0, 1);
		}
	}

	// The corner p_v against the capsule's side, and against the ball at each of its ends.
	void corner(const V &p_v) {
		tube(-p_v, c.half, -1, 1);
		ball(-c.half - p_v);
		ball(c.half - p_v);
	}

	// The ray p_o + dir * t against the round wall about the axis p_u through the origin, between p_lo and p_hi of it.
	void tube(const V &p_o, const V &p_u, double p_lo, double p_hi) {
		double uu = p_u.len2();
		if (uu <= 0) {
			return;
		}
		double du = c.dir.dot(p_u) / uu, ou = p_o.dot(p_u) / uu;
		V d = c.dir - p_u * du, o = p_o - p_u * ou; // across the axis
		double a = d.len2(), b = o.dot(d);
		if (a < 1e-18 || b >= 0) {
			return; // along the axis, or going away from it
		}
		double disc = b * b - a * (o.len2() - r * r);
		if (disc < 0) {
			return;
		}
		double t = (-b - sqrt(disc)) / a;
		if (t < 0 || t > c.end() || (best.hit && t >= best.t)) {
			return;
		}
		double k = ou + du * t;
		V n = (o + d * t) * (1 / r);
		if (n.dot(c.dir) > -GRAZE) {
			return;
		}
		// the capsule's own axis runs the other way round: the corner lies at -k of it, and the range is the same both ways
		if (k >= p_lo && k <= p_hi) {
			take(t, n);
		}
	}

	void ball(const V &p_o) {
		double b = p_o.dot(c.dir);
		if (b >= 0) {
			return;
		}
		V across = p_o - c.dir * b;
		double disc = r * r - across.len2();
		if (disc < 0) {
			return;
		}
		double t = -b - sqrt(disc);
		V n = (p_o + c.dir * t) * (1 / r);
		if (n.dot(c.dir) <= -GRAZE) {
			take(t, n);
		}
	}
};

// The way from a shape to the capsule's segment at the start of the cast, the shortest found so far.
// (the names near and far are macros of the Windows headers)
struct Near {
	V way;
	double d2 = INFINITY;

	void take(const V &p_way) {
		double l = p_way.len2();
		if (l < d2) {
			d2 = l;
			way = p_way;
		}
	}

	// between the segments q + e*t (the shape's) and p + d*s (the capsule's), s and t in 0..1
	void segments(const V &p, const V &d, const V &q, const V &e) {
		V w = p - q;
		double a = d.len2(), b = d.dot(e), c = e.len2(), dw = d.dot(w), ew = e.dot(w);
		double det = a * c - b * b;
		double s = det > 1e-14 * a * c ? clamp01((b * ew - c * dw) / det) : 0;
		double t = c > 0 ? clamp01((b * s + ew) / c) : 0;
		s = a > 0 ? clamp01((b * t - dw) / a) : 0; // the best s for that t, then the best t for that s
		t = c > 0 ? clamp01((b * s + ew) / c) : 0;
		take(w + d * s - e * t);
	}

	// from a flat piece to the point p, where the point's foot lies on the piece (an edge is nearer otherwise); true then
	bool face(const V &p, const V &a, const V &u, const V &v, bool triangle) {
		V n = u.cross(v), q = p - a;
		double n2 = n.len2();
		if (n2 <= 0) {
			return false;
		}
		double s = q.cross(v).dot(n) / n2, t = u.cross(q).dot(n) / n2;
		if (s < 0 || t < 0 || (triangle ? s + t > 1 : (s > 1 || t > 1))) {
			return false;
		}
		take(n * (q.dot(n) / n2));
		return true;
	}
};

enum Start {
	FREE, // outside the shape
	PRESSED, // touching it and going further in
	INSIDE, // in it, or touching it and not going further in: the cast passes the shape
};

// What the start of a cast is to a shape p_near away, r the sum of the radii. A press is a touch at 0.
inline Start start_of(const Cast &c, double r, const Near &p_near, Touch &r_best) {
	if (p_near.d2 >= r * r) {
		return FREE;
	}
	double d = sqrt(p_near.d2), depth = r - d;
	if (depth > SHALLOW || d <= 0) {
		return INSIDE;
	}
	V n = p_near.way * (1 / d);
	// along the surface is free, unless that has led half way through the allowance already
	if (n.dot(c.dir) >= (depth > SHALLOW / 2 ? 0 : -1e-6)) {
		return INSIDE;
	}
	if (r_best.hit && r_best.t <= 0) {
		return INSIDE;
	}
	r_best.t = 0;
	r_best.normal = n;
	r_best.hit = true;
	return PRESSED;
}

inline Start start_at_triangle(const Cast &c, const V &a, const V &b, const V &d, Touch &r_best) {
	V s0 = -c.half, sd = c.half * 2, u = b - a, v = d - a;
	V n = u.cross(v);
	double h0 = (s0 - a).dot(n), h1 = (c.half - a).dot(n);
	Near nearest;
	if ((h0 < 0) != (h1 < 0) && nearest.face(s0 + sd * (h0 / (h0 - h1)), a, u, v, true)) {
		return INSIDE; // the segment runs through the triangle
	}
	nearest.face(s0, a, u, v, true);
	nearest.face(c.half, a, u, v, true);
	nearest.segments(s0, sd, a, u);
	nearest.segments(s0, sd, b, d - b);
	nearest.segments(s0, sd, d, a - d);
	return start_of(c, c.radius, nearest, r_best);
}

// The capsule against one triangle; p_n is its front's unit normal. A one-sided triangle is passed from behind. A triangle the
// cast starts in is passed too, but for a shallow start (SHALLOW). r_best holds the nearest touch so far; true when this triangle is nearer.
inline bool cast_triangle(const Cast &c, const V &a, const V &b, const V &d, const V &p_n, bool two_sided, Touch &r_best) {
	double rate = c.dir.dot(p_n);
	if (!two_sided && rate >= 0) {
		return false;
	}
	V n = rate > 0 ? -p_n : p_n;
	// off the plane by more than the capsule reaches in this cast, on either side: no touch
	double at = -a.dot(n), reach = fabs(c.half.dot(n)) + c.radius;
	double end = at + c.dir.dot(n) * (r_best.hit ? r_best.t : c.length);
	if (end > reach || at < -reach) {
		return false;
	}
	if (at < reach) { // near its plane at the start
		Start start = start_at_triangle(c, a, b, d, r_best);
		if (start != FREE) {
			return start == PRESSED;
		}
	}
	Touch t = r_best;
	Caster k(c, 0, t);
	if (!k.face(a, b - a, d - a, n, true)) {
		k.edge(a, b - a);
		k.edge(b, d - b);
		k.edge(d, a - d);
		k.corner(a);
		k.corner(b);
		k.corner(d);
	}
	if (!t.hit || (r_best.hit && t.t >= r_best.t)) {
		return false;
	}
	r_best = t;
	return true;
}

inline Start start_at_box(const Cast &c, const V &p_m, const V p_ax[3], const V p_n[3], Touch &r_best) {
	V s0 = -c.half, sd = c.half * 2;
	double lo = 0, hi = 1;
	for (int i = 0; i < 3 && lo <= hi; i++) {
		double e = fabs(p_ax[i].dot(p_n[i])), o = (s0 - p_m).dot(p_n[i]), d = sd.dot(p_n[i]);
		if (fabs(d) < 1e-12) {
			if (fabs(o) > e) {
				hi = -1;
			}
			continue;
		}
		double a = (-e - o) / d, b = (e - o) / d;
		lo = fmax(lo, fmin(a, b));
		hi = fmin(hi, fmax(a, b));
	}
	if (lo <= hi) {
		return INSIDE; // the segment runs through the box
	}
	Near nearest;
	for (int i = 0; i < 3; i++) {
		int j = (i + 1) % 3, l = (i + 2) % 3;
		for (int s = -1; s <= 1; s += 2) {
			V o = p_m + p_ax[i] * s - p_ax[j] - p_ax[l];
			nearest.face(s0, o, p_ax[j] * 2, p_ax[l] * 2, false);
			nearest.face(c.half, o, p_ax[j] * 2, p_ax[l] * 2, false);
		}
		for (int q = 0; q < 4; q++) {
			nearest.segments(s0, sd, p_m + p_ax[j] * (q & 1 ? 1 : -1) + p_ax[l] * (q & 2 ? 1 : -1) - p_ax[i], p_ax[i] * 2);
		}
	}
	return start_of(c, c.radius, nearest, r_best);
}

// The capsule against a box: p_m its middle, p_ax its three half axes.
inline bool cast_box(const Cast &c, const V &p_m, const V p_ax[3], Touch &r_best) {
	V n[3];
	double rate[3];
	const double nearest_t = r_best.hit ? r_best.t : c.length;
	bool close = true; // may touch the box at the start
	for (int i = 0; i < 3; i++) {
		V w = p_ax[(i + 1) % 3].cross(p_ax[(i + 2) % 3]);
		double l2 = w.len2();
		if (l2 <= 0) {
			return false;
		}
		n[i] = w * (1 / sqrt(l2));
		rate[i] = c.dir.dot(n[i]);
		// the middle's way along this axis against the grown box: no overlap in the whole cast, no touch
		double reach = fabs(p_ax[i].dot(n[i])) + fabs(c.half.dot(n[i])) + c.radius;
		double s = -p_m.dot(n[i]), e = s + rate[i] * nearest_t;
		close = close && fabs(s) < reach;
		if ((s > reach && e > reach) || (s < -reach && e < -reach)) {
			return false;
		}
	}
	if (close) {
		Start start = start_at_box(c, p_m, p_ax, n, r_best);
		if (start != FREE) {
			return start == PRESSED;
		}
	}
	Touch t = r_best;
	Caster k(c, 0, t);
	// the sides that face the cast; an edge or corner can only be met first where one of its sides does
	double sign[3];
	bool flat = false;
	for (int i = 0; i < 3 && !flat; i++) {
		double outward = p_ax[i].dot(n[i]) < 0 ? -1 : 1;
		sign[i] = rate[i] * outward > 0 ? -1 : 1; // the side of axis i that opposes dir
		if (rate[i] == 0) {
			continue;
		}
		V u = p_ax[(i + 1) % 3], v = p_ax[(i + 2) % 3];
		flat = k.face(p_m + p_ax[i] * sign[i] - u - v, u * 2, v * 2, n[i] * (sign[i] * outward), false);
	}
	for (int i = 0; i < 3 && !flat; i++) {
		int j = (i + 1) % 3, l = (i + 2) % 3;
		for (int q = 0; q < 4; q++) {
			double sj = q & 1 ? 1 : -1, sl = q & 2 ? 1 : -1;
			if ((sj == sign[j] && rate[j] != 0) || (sl == sign[l] && rate[l] != 0)) {
				k.edge(p_m + p_ax[j] * sj + p_ax[l] * sl - p_ax[i], p_ax[i] * 2);
			}
		}
	}
	for (int q = 0; q < 8 && !flat; q++) {
		double s0 = q & 1 ? 1 : -1, s1 = q & 2 ? 1 : -1, s2 = q & 4 ? 1 : -1;
		if ((s0 == sign[0] && rate[0] != 0) || (s1 == sign[1] && rate[1] != 0) || (s2 == sign[2] && rate[2] != 0)) {
			k.corner(p_m + p_ax[0] * s0 + p_ax[1] * s1 + p_ax[2] * s2);
		}
	}
	if (!t.hit || (r_best.hit && t.t >= r_best.t)) {
		return false;
	}
	r_best = t;
	return true;
}

// The capsule against another capsule (p_m its middle, p_half its half segment, p_radius).
inline bool cast_capsule(const Cast &c, const V &p_m, const V &p_half, double p_radius, Touch &r_best) {
	Near nearest;
	nearest.segments(-c.half, c.half * 2, p_m - p_half, p_half * 2);
	Start start = start_of(c, c.radius + p_radius, nearest, r_best);
	if (start != FREE) {
		return start == PRESSED;
	}
	Touch t = r_best;
	Caster k(c, p_radius, t);
	k.edge(p_m - p_half, p_half * 2);
	k.corner(p_m - p_half);
	k.corner(p_m + p_half);
	if (!t.hit || (r_best.hit && t.t >= r_best.t)) {
		return false;
	}
	r_best = t;
	return true;
}

} // namespace ms2cast
