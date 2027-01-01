#pragma once

#include <penumbra/base.h>
#include <math.h>

static constexpr f32 PI      = 3.14159265358979323846f;
static constexpr f32 TAU     = 6.28318530717958647692f;
static constexpr f32 DEG2RAD = PI / 180.0f;
static constexpr f32 RAD2DEG = 180.0f / PI;

inline constexpr f32 f32_min(f32 a, f32 b) { return a < b ? a : b; }
inline constexpr f32 f32_max(f32 a, f32 b) { return a > b ? a : b; }
inline constexpr f32 f32_clamp(f32 v, f32 low, f32 high) { return f32_max(low, f32_min(v, high)); }
inline constexpr f32 f32_lerp(f32 a, f32 b, f32 t) { return a + (b - a) * t; }
inline constexpr f32 f32_abs(f32 v) { return v >= 0 ? v : -v; }

inline constexpr s32 s32_min(s32 a, s32 b) { return a < b ? a : b; }
inline constexpr s32 s32_max(s32 a, s32 b) { return a > b ? a : b; }
inline constexpr s32 s32_clamp(s32 v, s32 low, s32 high) { return s32_max(low, s32_min(v, high)); }

inline constexpr u32 u32_min(u32 a, u32 b) { return a < b ? a : b; }
inline constexpr u32 u32_max(u32 a, u32 b) { return a > b ? a : b; }
inline constexpr u32 u32_clamp(u32 v, u32 low, u32 high) { return u32_max(low, u32_min(v, high)); }
inline constexpr u32 u32_log2(u32 v) { return v == 0 ? 0 : (31u - __builtin_clz(v)); }

struct Vec2f { 
	union {
		struct { f32 x, y; };
		f32 e[2];
	};

	constexpr Vec2f() = default;
	constexpr Vec2f(f32 x, f32 y) : x(x), y(y) {}

 	constexpr f32& operator[](u32 i) { return e[i]; }
        constexpr const f32& operator[](u32 i) const { return e[i]; }
};

struct Vec3f { 
	union {
		struct { f32 x, y, z; };
		struct { Vec2f xy; f32 _z; };
		f32 e[3];
	};

	constexpr Vec3f() = default;
	constexpr Vec3f(f32 x, f32 y, f32 z) : x(x), y(y), z(z) {}
	constexpr Vec3f(Vec2f xy, f32 z) : x(xy.x), y(xy.y), z(z) {}
	 
	constexpr f32& operator[](u32 i) { return e[i]; }
        constexpr const f32& operator[](u32 i) const { return e[i]; }
};

struct Vec4f { 
	union {
		struct { f32 x, y, z, w; };
		struct { Vec3f xyz; f32 _w; };
		struct { Vec2f xy, zw; };
		f32 e[4];
	};

	constexpr Vec4f() = default;
	constexpr Vec4f(f32 x, f32 y, f32 z, f32 w) : x(x), y(y), z(z), w(w) {}
	constexpr Vec4f(Vec3f xyz, f32 w) : x(xyz.x), y(xyz.y), z(xyz.z), w(w) {}

	constexpr f32& operator[](u32 i) { return e[i]; }
	constexpr const f32& operator[](u32 i) const { return e[i]; }
};

struct Mat4f { 
	union {
		Vec4f cols[4];
		f32 m[16]; 
	};

	constexpr Mat4f() = default;

	constexpr Mat4f(Vec4f c0, Vec4f c1, Vec4f c2, Vec4f c3)
        : cols{c0, c1, c2, c3} {}

	constexpr Mat4f(
            f32 m00, f32 m01, f32 m02, f32 m03,
            f32 m10, f32 m11, f32 m12, f32 m13,
            f32 m20, f32 m21, f32 m22, f32 m23,
            f32 m30, f32 m31, f32 m32, f32 m33
    	) : cols{
            {m00, m10, m20, m30},
            {m01, m11, m21, m31},
            {m02, m12, m22, m32},
            {m03, m13, m23, m33}
        } {}

	constexpr Vec4f& operator[](u32 col) { return cols[col]; }
	constexpr const Vec4f& operator[](u32 col) const { return cols[col]; }
};

struct Quatf { f32 x, y, z, w; };

struct Vec2u {
    union {
        struct { u32 x, y; };
        struct { u32 w, h; };
        u32 e[2];
    };
    
    constexpr Vec2u() = default;
    constexpr Vec2u(u32 x, u32 y) : x(x), y(y) {}
    
    constexpr u32& operator[](u32 i) { return e[i]; }
    constexpr const u32& operator[](u32 i) const { return e[i]; }
};

struct Vec3u {
    union {
        struct { u32 x, y, z; };
        struct { u32 w, h, d; };
        struct { Vec2u xy; u32 _z; };
        u32 e[3];
    };
	
    constexpr Vec3u() = default;
    constexpr Vec3u(u32 x, u32 y, u32 z) : x(x), y(y), z(z) {}
    constexpr Vec3u(Vec2u xy, u32 z) : x(xy.x), y(xy.y), z(z) {}

    constexpr u32& operator[](u32 i) { return e[i]; }
    constexpr const u32& operator[](u32 i) const { return e[i]; }
};

assert_size(Vec2f, 8);
assert_size(Vec3f, 12);
assert_size(Vec4f, 16);
assert_size(Mat4f, 64);
assert_size(Quatf, 16);
assert_size(Vec2u, 8);
assert_size(Vec3u, 12);

inline constexpr Vec2f operator+(Vec2f a, Vec2f b) { return {a.x + b.x, a.y + b.y}; }
inline constexpr Vec2f operator-(Vec2f a, Vec2f b) { return {a.x - b.x, a.y - b.y}; }
inline constexpr Vec2f operator-(Vec2f v) 	   { return {-v.x, -v.y}; }
inline constexpr Vec2f operator*(Vec2f v, f32 s)  { return {v.x * s, v.y * s}; }
inline constexpr Vec2f operator*(f32 s, Vec2f v)  { return {v.x * s, v.y * s}; }
inline constexpr Vec2f operator/(Vec2f v, f32 s)    { f32 inv = 1.0f / s; return {v.x * inv, v.y * inv}; }

inline constexpr Vec2f& operator+=(Vec2f& a, Vec2f b) { return a = a + b; }
inline constexpr Vec2f& operator-=(Vec2f& a, Vec2f b) { return a = a - b; }
inline constexpr Vec2f& operator*=(Vec2f& a, f32 s)   { return a = a * s; }
inline constexpr Vec2f& operator/=(Vec2f& a, f32 s)   { return a = a / s; }

inline constexpr Vec2f vec2f_zero()			   { return {0.0f, 0.0f}; }
inline constexpr Vec2f vec2f_smul(Vec2f a, Vec2f b)        { return {a.x * b.x, a.y * b.y}; }
inline constexpr f32   vec2f_dot(Vec2f a, Vec2f b)         { return a.x * b.x + a.y * b.y; }
inline constexpr f32   vec2f_length_sq(Vec2f v)            { return vec2f_dot(v, v); }
inline           f32   vec2f_length(Vec2f v)               { return sqrtf(vec2f_dot(v, v)); }
inline constexpr Vec2f vec2f_lerp(Vec2f a, Vec2f b, f32 t) { return a + (b - a) * t; }
inline           Vec2f vec2f_normalize(Vec2f v)
{
	f32 len = vec2f_length(v);
	return len > 0.0f ? v * (1.0f / len) : Vec2f{0.0f, 0.0f};
}

inline constexpr Vec3f operator+(Vec3f a, Vec3f b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline constexpr Vec3f operator-(Vec3f a, Vec3f b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline constexpr Vec3f operator-(Vec3f v)          { return {-v.x, -v.y, -v.z}; }
inline constexpr Vec3f operator*(Vec3f v, f32 s)   { return {v.x * s, v.y * s, v.z * s}; }
inline constexpr Vec3f operator*(f32 s, Vec3f v)   { return {v.x * s, v.y * s, v.z * s}; }
inline constexpr Vec3f operator/(Vec3f v, f32 s)     { f32 inv = 1.0f / s; return {v.x * inv, v.y * inv, v.z * inv}; }

inline constexpr Vec3f& operator+=(Vec3f& a, Vec3f b) { return a = a + b; }
inline constexpr Vec3f& operator-=(Vec3f& a, Vec3f b) { return a = a - b; }
inline constexpr Vec3f& operator*=(Vec3f& a, f32 s)   { return a = a * s; }
inline constexpr Vec3f& operator/=(Vec3f& a, f32 s)   { return a = a / s; }

inline constexpr Vec3f vec3f_zero()			   { return {0.0f, 0.0f, 0.0f}; }
inline constexpr Vec3f vec3f_one()			   { return {1.0f, 1.0f, 1.0f}; }
inline constexpr Vec3f vec3f_world_up()			   { return {0.0f, 1.0f, 0.0f}; }
inline constexpr Vec3f vec3f_world_forward()		   { return {0.0f, 0.0f, -1.0f}; }
inline constexpr Vec3f vec3f_world_right()		   { return {1.0f, 0.0f, 0.0f}; }
inline constexpr Vec3f vec3f_smul(Vec3f a, Vec3f b)        { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
inline constexpr f32 vec3f_dot(Vec3f a, Vec3f b)           { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline           f32 vec3f_length(Vec3f v)                 { return sqrtf(vec3f_dot(v, v)); }
inline constexpr Vec3f vec3f_lerp(Vec3f a, Vec3f b, f32 t) { return a + (b - a) * t; }
inline Vec3f vec3f_normalize(Vec3f v)
{
	f32 len = vec3f_length(v);
	return len > 0.0f ? v * (1.0f / len) : Vec3f{0.0f, 0.0f, 0.0f};
}

inline constexpr Vec3f vec3f_cross(Vec3f a, Vec3f b)
{
	return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

inline constexpr Vec4f operator+(Vec4f a, Vec4f b) { return {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; }
inline constexpr Vec4f operator-(Vec4f a, Vec4f b) { return {a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w}; }
inline constexpr Vec4f operator-(Vec4f v)          { return {-v.x, -v.y, -v.z, -v.w}; }
inline constexpr Vec4f operator*(Vec4f v, f32 s)   { return {v.x * s, v.y * s, v.z * s, v.w * s}; }
inline constexpr Vec4f operator*(f32 s, Vec4f v)   { return {v.x * s, v.y * s, v.z * s, v.w * s}; }
inline constexpr Vec4f operator/(Vec4f v, f32 s)     { f32 inv = 1.0f / s; return {v.x * inv, v.y * inv, v.z * inv, v.w * inv}; }

inline constexpr Vec4f& operator+=(Vec4f& a, Vec4f b) { return a = a + b; }
inline constexpr Vec4f& operator-=(Vec4f& a, Vec4f b) { return a = a - b; }
inline constexpr Vec4f& operator*=(Vec4f& a, f32 s)   { return a = a * s; }
inline constexpr Vec4f& operator/=(Vec4f& a, f32 s)   { return a = a / s; }

inline constexpr Vec4f vec4f_zero()		    { return {0.0f, 0.0f, 0.0f, 0.0f}; }
inline constexpr Vec4f vec4f_smul(Vec4f a, Vec4f b) { return {a.x * b.x, a.y * b.y, a.z * b.z, a.w * b.w}; }
inline constexpr f32   vec4f_dot(Vec4f a, Vec4f b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
inline constexpr Vec4f vec4f_lerp(Vec4f a, Vec4f b, f32 t) { return a + (b - a) * t; }
inline constexpr Vec4f vec4f_clamp(Vec4f v, Vec4f lo, Vec4f hi) 
{
	return {
		v.x < lo.x ? lo.x : (v.x > hi.x ? hi.x : v.x),
        	v.y < lo.y ? lo.y : (v.y > hi.y ? hi.y : v.y),
        	v.z < lo.z ? lo.z : (v.z > hi.z ? hi.z : v.z),
        	v.w < lo.w ? lo.w : (v.w > hi.w ? hi.w : v.w),
    	};
}
inline constexpr Vec4f vec4f_round(Vec4f v)
{
	return {
		roundf(v.x),
		roundf(v.y),
		roundf(v.z),
		roundf(v.w)
	};
}

inline constexpr bool  operator==(Vec2u a, Vec2u b) { return a.x == b.x && a.y == b.y; }
inline constexpr bool  operator!=(Vec2u a, Vec2u b) { return !(a == b); }
inline constexpr Vec2u operator+(Vec2u a, Vec2u b) { return {a.x + b.x, a.y + b.y}; }
inline constexpr Vec2u operator-(Vec2u a, Vec2u b) { return {a.x - b.x, a.y - b.y}; }
inline constexpr Vec2u operator*(Vec2u a, u32 s)   { return {a.x * s, a.y * s}; }
inline constexpr Vec2u operator/(Vec2u a, u32 s)   { return {a.x / s, a.y / s}; }

inline constexpr Vec2u& operator+=(Vec2u& a, Vec2u b) { return a = a + b; }
inline constexpr Vec2u& operator-=(Vec2u& a, Vec2u b) { return a = a - b; }
inline constexpr Vec2u& operator*=(Vec2u& a, f32 s)   { return a = a * s; }
inline constexpr Vec2u& operator/=(Vec2u& a, f32 s)   { return a = a / s; }

inline constexpr bool  operator==(Vec3u a, Vec3u b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
inline constexpr bool  operator!=(Vec3u a, Vec3u b) { return !(a == b); }
inline constexpr Vec3u operator+(Vec3u a, Vec3u b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline constexpr Vec3u operator-(Vec3u a, Vec3u b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline constexpr Vec3u operator*(Vec3u a, u32 s)   { return {a.x * s, a.y * s, a.z * s}; }
inline constexpr Vec3u operator/(Vec3u a, u32 s)   { return {a.x / s, a.y / s, a.z / s}; }

inline constexpr Vec3u& operator+=(Vec3u& a, Vec3u b) { return a = a + b; }
inline constexpr Vec3u& operator-=(Vec3u& a, Vec3u b) { return a = a - b; }
inline constexpr Vec3u& operator*=(Vec3u& a, f32 s)   { return a = a * s; }
inline constexpr Vec3u& operator/=(Vec3u& a, f32 s)   { return a = a / s; }

inline constexpr Quatf quatf_identity() { return {0.0f, 0.0f, 0.0f, 1.0f}; }

inline constexpr Quatf quatf_mul(Quatf a, Quatf b) 
{
	return {
		a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        	a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
		a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
		a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z
	};
}

inline constexpr Quatf quatf_conjugate(Quatf q) { return {-q.x, -q.y, -q.z, q.w}; }
inline constexpr f32   quatf_dot(Quatf a, Quatf b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
inline           Quatf quatf_normalize(Quatf q)
{
	f32 len = sqrtf(quatf_dot(q, q));
	if(len <= 0.0f) return quatf_identity();
	f32 inv = 1.0f / len;
	return {q.x * inv, q.y * inv, q.z * inv, q.w * inv};
}
inline           Quatf quatf_from_axis_angle(Vec3f axis, f32 angle_rad)
{
	f32 half = angle_rad * 0.5f;
	f32 s = sinf(half);
	Vec3f n = vec3f_normalize(axis);
	return {n.x * s, n.y * s, n.z * s, cosf(half)};
}

inline Quatf quatf_nlerp(Quatf a, Quatf b, f32 t)
{
	if(quatf_dot(a, b) < 0.0f) {
		b = {-b.x, -b.y, -b.z, -b.w};
	}

	return quatf_normalize(Quatf{
		f32_lerp(a.x, b.x, t),
		f32_lerp(a.y, b.y, t),
		f32_lerp(a.z, b.z, t),
		f32_lerp(a.w, b.w, t)
	});
}

inline constexpr Vec3f quatf_rotate_vec3f(Quatf q, Vec3f v)
{
	Vec3f t = 2.0f * vec3f_cross(Vec3f{q.x, q.y, q.z}, v);
	return v + q.w * t + vec3f_cross(Vec3f{q.x, q.y, q.z}, t);
}

inline constexpr Mat4f mat4f_identity()
{
	return {
		{1.0f, 0.0f, 0.0f, 0.0f},
		{0.0f, 1.0f, 0.0f, 0.0f},
		{0.0f, 0.0f, 1.0f, 0.0f},
		{0.0f, 0.0f, 0.0f, 1.0f}
	};
}

inline constexpr Vec4f mat4f_mulv(const Mat4f& m, Vec4f v)
{
	return m.cols[0] * v.x + m.cols[1] * v.y + m.cols[2] * v.z + m.cols[3] * v.w;
}

inline constexpr Vec3f mat4f_mulp(const Mat4f& m, Vec3f p)
{
	return {
		m.cols[0].x * p.x + m.cols[1].x * p.y + m.cols[2].x * p.z + m.cols[3].x,
		m.cols[0].y * p.x + m.cols[1].y * p.y + m.cols[2].y * p.z + m.cols[3].y,
		m.cols[0].z * p.x + m.cols[1].z * p.y + m.cols[2].z * p.z + m.cols[3].z
	};
}

inline constexpr Vec3f mat4f_muld(const Mat4f& m, Vec3f d)
{
	return {
		m.cols[0].x * d.x + m.cols[1].x * d.y + m.cols[2].x * d.z,
		m.cols[0].y * d.x + m.cols[1].y * d.y + m.cols[2].y * d.z,
		m.cols[0].z * d.x + m.cols[1].z * d.y + m.cols[2].z * d.z
	};
}

inline constexpr Mat4f mat4f_mul(const Mat4f& a, const Mat4f& b)
{
	Mat4f r{};
	for(u32 c = 0; c < 4; ++c) 
		r.cols[c] = mat4f_mulv(a, b.cols[c]);

	return r;
}

inline constexpr Mat4f mat4f_transpose(const Mat4f& m)
{
	return {
		{m[0][0], m[1][0], m[2][0], m[3][0]},
		{m[0][1], m[1][1], m[2][1], m[3][1]},
		{m[0][2], m[1][2], m[2][2], m[3][2]},
		{m[0][3], m[1][3], m[2][3], m[3][3]}
	};
}

inline constexpr Mat4f mat4f_inverse_rigid(const Mat4f& m) 
{
	Mat4f inv = mat4f_identity();
	inv[0] = {m[0][0], m[1][0], m[2][0], 0.0f};
	inv[1] = {m[0][1], m[1][1], m[2][1], 0.0f};
	inv[2] = {m[0][2], m[1][2], m[2][2], 0.0f};
	Vec3f t = m[3].xyz;
	inv[3] = {-vec3f_dot(m[0].xyz, t), -vec3f_dot(m[1].xyz, t), -vec3f_dot(m[2].xyz, t), 1.0f};
	return inv;
}

inline Mat4f mat4f_inverse(const Mat4f& mat) 
{
	const f32* m = mat.m;
	
	f32 inv[16];
	inv[0]  =  m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
	inv[4]  = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
	inv[8]  =  m[4]*m[9]*m[15]  - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
	inv[12] = -m[4]*m[9]*m[14]  + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
	inv[1]  = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
	inv[5]  =  m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
	inv[9]  = -m[0]*m[9]*m[15]  + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
	inv[13] =  m[0]*m[9]*m[14]  - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
	inv[2]  =  m[1]*m[6]*m[15]  - m[1]*m[7]*m[14]  - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7]  - m[13]*m[3]*m[6];
	inv[6]  = -m[0]*m[6]*m[15]  + m[0]*m[7]*m[14]  + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7]  + m[12]*m[3]*m[6];
	inv[10] =  m[0]*m[5]*m[15]  - m[0]*m[7]*m[13]  - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7]  - m[12]*m[3]*m[5];
	inv[14] = -m[0]*m[5]*m[14]  + m[0]*m[6]*m[13]  + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6]  + m[12]*m[2]*m[5];
	inv[3]  = -m[1]*m[6]*m[11]  + m[1]*m[7]*m[10]  + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7]   + m[9]*m[3]*m[6];
	inv[7]  =  m[0]*m[6]*m[11]  - m[0]*m[7]*m[10]  - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7]   - m[8]*m[3]*m[6];
	inv[11] = -m[0]*m[5]*m[11]  + m[0]*m[7]*m[9]   + m[4]*m[1]*m[11] - m[4]*m[3]*m[9]  - m[8]*m[1]*m[7]   + m[8]*m[3]*m[5];
	inv[15] =  m[0]*m[5]*m[10]  - m[0]*m[6]*m[9]   - m[4]*m[1]*m[10] + m[4]*m[2]*m[9]  + m[8]*m[1]*m[6]   - m[8]*m[2]*m[5];

	f32 det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
	if (det == 0.0f) return mat4f_identity();
	f32 inv_det = 1.0f / det;

	Mat4f out{};
	for (u32 i = 0; i < 16; ++i)
		out.m[i] = inv[i] * inv_det;

	return out;
}

inline constexpr Mat4f mat4f_from_quatf(Quatf q)
{
	f32 xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
	f32 xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
	f32 wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
	
	Mat4f r = mat4f_identity();
	r[0] = {1.0f - 2.0f * (yy + zz), 2.0f * (xy + wz),        2.0f * (xz - wy),        0.0f};
	r[1] = {2.0f * (xy - wz),        1.0f - 2.0f * (xx + zz), 2.0f * (yz + wx),        0.0f};
	r[2] = {2.0f * (xz + wy),        2.0f * (yz - wx),        1.0f - 2.0f * (xx + yy), 0.0f};
	
	return r;
}

inline constexpr Mat4f mat4f_ortho(f32 left, f32 right, f32 bottom, f32 top, f32 near, f32 far)
{
	const f32 inv_rl = 1.0f / (right - left);
	const f32 inv_tb = 1.0f / (top - bottom);
	const f32 inv_fn = 1.0f / (far - near);

	return {
		2.0f * inv_rl,           0.0f,     0.0f, -(right + left) * inv_rl,
		0.0f,          -2.0f * inv_tb,     0.0f,   (top + bottom) * inv_tb,
		0.0f,                    0.0f, -inv_fn,            -near * inv_fn,
		0.0f,                    0.0f,     0.0f,                      1.0f
	};
}
