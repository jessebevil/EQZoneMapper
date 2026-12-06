//
// Math.h
//
// The small amount of vector/matrix math EQZoneMapper needs. Matrices are column-major like
// OpenGL's, so a Mat4 can be handed straight to glLoadMatrixf.
//
// The matrix products sum their terms in a fixed order on purpose: model placement goes through
// them, and generated maps are expected to come out the same from one build to the next.
//

#pragma once

#include <algorithm>
#include <cmath>

constexpr float PI = 3.14159265358979323846f;

inline float Radians(float degrees) { return degrees * 0.01745329251994329576923690768489f; }

struct Vec3
{
	float x = 0.f, y = 0.f, z = 0.f;

	constexpr Vec3() = default;
	constexpr Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
	constexpr explicit Vec3(float v) : x(v), y(v), z(v) {}

	float& operator[](int i) { return (&x)[i]; }
	float operator[](int i) const { return (&x)[i]; }

	float* data() { return &x; }

	Vec3 operator+(const Vec3& o) const { return { x + o.x, y + o.y, z + o.z }; }
	Vec3 operator-(const Vec3& o) const { return { x - o.x, y - o.y, z - o.z }; }
	Vec3 operator-() const { return { -x, -y, -z }; }
	Vec3 operator*(float s) const { return { x * s, y * s, z * s }; }
	Vec3 operator/(float s) const { return { x / s, y / s, z / s }; }
	Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
	Vec3& operator-=(const Vec3& o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
	Vec3& operator*=(float s) { x *= s; y *= s; z *= s; return *this; }

	bool operator==(const Vec3&) const = default;
};

inline Vec3 operator*(float s, const Vec3& v) { return v * s; }

inline float Dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(const Vec3& a, const Vec3& b)
{
	return { a.y * b.z - b.y * a.z, a.z * b.x - b.z * a.x, a.x * b.y - b.x * a.y };
}
inline float Length(const Vec3& v) { return std::sqrt(Dot(v, v)); }
inline float Distance(const Vec3& a, const Vec3& b) { return Length(a - b); }
inline Vec3 Normalize(const Vec3& v) { return v / Length(v); }
inline Vec3 Min(const Vec3& a, const Vec3& b) { return { (std::min)(a.x, b.x), (std::min)(a.y, b.y), (std::min)(a.z, b.z) }; }
inline Vec3 Max(const Vec3& a, const Vec3& b) { return { (std::max)(a.x, b.x), (std::max)(a.y, b.y), (std::max)(a.z, b.z) }; }
inline Vec3 Clamp(const Vec3& v, float lo, float hi)
{
	return { (std::clamp)(v.x, lo, hi), (std::clamp)(v.y, lo, hi), (std::clamp)(v.z, lo, hi) };
}

struct Vec4
{
	float x = 0.f, y = 0.f, z = 0.f, w = 0.f;

	constexpr Vec4() = default;
	constexpr Vec4(float x_, float y_, float z_, float w_) : x(x_), y(y_), z(z_), w(w_) {}
	constexpr Vec4(const Vec3& v, float w_) : x(v.x), y(v.y), z(v.z), w(w_) {}

	float& operator[](int i) { return (&x)[i]; }
	float operator[](int i) const { return (&x)[i]; }

	Vec3 xyz() const { return { x, y, z }; }

	Vec4 operator+(const Vec4& o) const { return { x + o.x, y + o.y, z + o.z, w + o.w }; }
	Vec4 operator*(float s) const { return { x * s, y * s, z * s, w * s }; }
};

struct Mat4
{
	Vec4 col[4]; // identity by default

	Mat4() : col{ { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } } {}

	Vec4& operator[](int i) { return col[i]; }
	const Vec4& operator[](int i) const { return col[i]; }

	const float* data() const { return &col[0].x; }

	Vec4 operator*(const Vec4& v) const
	{
		return (col[0] * v.x + col[1] * v.y) + (col[2] * v.z + col[3] * v.w);
	}

	Mat4 operator*(const Mat4& m) const
	{
		Mat4 r;
		for (int i = 0; i < 4; ++i)
			r.col[i] = col[0] * m.col[i].x + col[1] * m.col[i].y + col[2] * m.col[i].z + col[3] * m.col[i].w;
		return r;
	}

	Mat4& operator*=(const Mat4& m) { return *this = *this * m; }

	Vec3 TransformPoint(const Vec3& p) const { return (*this * Vec4(p, 1.f)).xyz(); }
};

inline Mat4 Translate(const Mat4& m, const Vec3& v)
{
	Mat4 r = m;
	r.col[3] = m.col[0] * v.x + m.col[1] * v.y + m.col[2] * v.z + m.col[3];
	return r;
}

inline Mat4 Scale(const Mat4& m, const Vec3& v)
{
	Mat4 r;
	r.col[0] = m.col[0] * v.x;
	r.col[1] = m.col[1] * v.y;
	r.col[2] = m.col[2] * v.z;
	r.col[3] = m.col[3];
	return r;
}

// Rotation from Euler angles in radians (pitch about x, yaw about y, roll about z), built the
// way a quaternion made from those angles would rotate.
inline Mat4 RotationFromEuler(const Vec3& angles)
{
	const float cx = std::cos(angles.x * 0.5f), cy = std::cos(angles.y * 0.5f), cz = std::cos(angles.z * 0.5f);
	const float sx = std::sin(angles.x * 0.5f), sy = std::sin(angles.y * 0.5f), sz = std::sin(angles.z * 0.5f);

	const float w = cx * cy * cz + sx * sy * sz;
	const float x = sx * cy * cz - cx * sy * sz;
	const float y = cx * sy * cz + sx * cy * sz;
	const float z = cx * cy * sz - sx * sy * cz;

	const float xx = x * x, yy = y * y, zz = z * z;
	const float xz = x * z, xy = x * y, yz = y * z;
	const float wx = w * x, wy = w * y, wz = w * z;

	Mat4 r;
	r.col[0] = { 1.f - 2.f * (yy + zz), 2.f * (xy + wz), 2.f * (xz - wy), 0.f };
	r.col[1] = { 2.f * (xy - wz), 1.f - 2.f * (xx + zz), 2.f * (yz + wx), 0.f };
	r.col[2] = { 2.f * (xz + wy), 2.f * (yz - wx), 1.f - 2.f * (xx + yy), 0.f };
	return r;
}

// Right-handed perspective projection with OpenGL's -1..1 depth range.
inline Mat4 Perspective(float fovY, float aspect, float zNear, float zFar)
{
	const float f = 1.f / std::tan(fovY * 0.5f);

	Mat4 r;
	r.col[0] = { f / aspect, 0.f, 0.f, 0.f };
	r.col[1] = { 0.f, f, 0.f, 0.f };
	r.col[2] = { 0.f, 0.f, -(zFar + zNear) / (zFar - zNear), -1.f };
	r.col[3] = { 0.f, 0.f, -(2.f * zFar * zNear) / (zFar - zNear), 0.f };
	return r;
}

// Right-handed view matrix looking from eye towards center.
inline Mat4 LookAt(const Vec3& eye, const Vec3& center, const Vec3& up)
{
	const Vec3 f = Normalize(center - eye);
	const Vec3 s = Normalize(Cross(f, up));
	const Vec3 u = Cross(s, f);

	Mat4 r;
	r.col[0] = { s.x, u.x, -f.x, 0.f };
	r.col[1] = { s.y, u.y, -f.y, 0.f };
	r.col[2] = { s.z, u.z, -f.z, 0.f };
	r.col[3] = { -Dot(s, eye), -Dot(u, eye), Dot(f, eye), 1.f };
	return r;
}

inline Mat4 Inverse(const Mat4& m)
{
	const float* a = m.data();
	float inv[16];

	inv[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] + a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
	inv[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] - a[8] * a[7] * a[14] - a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
	inv[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] + a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
	inv[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] - a[8] * a[6] * a[13] - a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
	inv[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] - a[9] * a[3] * a[14] - a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
	inv[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] + a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
	inv[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] - a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
	inv[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] + a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
	inv[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] + a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
	inv[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] - a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
	inv[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] + a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
	inv[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] - a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
	inv[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] - a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
	inv[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] + a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
	inv[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] - a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
	inv[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] + a[8] * a[1] * a[6] - a[8] * a[2] * a[5];

	const float det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
	const float invDet = det != 0.f ? 1.f / det : 0.f;

	Mat4 r;
	for (int c = 0; c < 4; ++c)
		r.col[c] = { inv[c * 4] * invDet, inv[c * 4 + 1] * invDet, inv[c * 4 + 2] * invDet, inv[c * 4 + 3] * invDet };
	return r;
}

// Object space -> window coordinates (depth 0..1). viewport = x, y, width, height.
inline Vec3 Project(const Vec3& p, const Mat4& view, const Mat4& proj, const Vec4& viewport)
{
	Vec4 t = proj * (view * Vec4(p, 1.f));
	t = t * (1.f / t.w);

	return {
		viewport.x + viewport.z * (t.x * 0.5f + 0.5f),
		viewport.y + viewport.w * (t.y * 0.5f + 0.5f),
		t.z * 0.5f + 0.5f,
	};
}

// Window coordinates (depth 0..1) -> object space.
inline Vec3 Unproject(const Vec3& window, const Mat4& view, const Mat4& proj, const Vec4& viewport)
{
	const Vec4 ndc(
		(window.x - viewport.x) / viewport.z * 2.f - 1.f,
		(window.y - viewport.y) / viewport.w * 2.f - 1.f,
		window.z * 2.f - 1.f,
		1.f);

	const Vec4 t = Inverse(proj * view) * ndc;
	return t.xyz() / t.w;
}
