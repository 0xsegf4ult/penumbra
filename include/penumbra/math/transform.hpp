#pragma once

#include <penumbra/math/matrix.hpp>
#include <penumbra/math/quaternion.hpp>
#include <penumbra/math/vector.hpp>
#include <cmath>
#include <format>

namespace penumbra
{

template <typename T>
struct basic_transform
{
	constexpr basic_transform() noexcept : translation{T(0.0)}, rotation{basic_quat<T>::identity()}, scale{T(1.0)} {}
	constexpr basic_transform(Vector<T, 3> t, basic_quat<T> r, Vector<T, 3> s) noexcept : translation{t}, rotation{r}, scale{s} {}

	constexpr basic_transform<T>& translate(const Vector<T, 3>& pos) noexcept
	{
		translation += pos;
		return *this;
	}

	constexpr basic_transform<T>& set_scale(const Vector<T, 3>& v) noexcept
	{
		scale = v;
		return *this;
	}

	constexpr static basic_transform<T> inverse(const basic_transform<T>& t)
	{
		const basic_quat<T> rot_inv = ~t.rotation;
		const Vector<T, 4> rotated = Vector<T, 4>{-t.translation, T(1.0)} * basic_quat<T>::make_mat4(rot_inv);
		const Vector<T, 3> inv_trans{rotated.x / t.scale.x, rotated.y / t.scale.y, rotated.z / t.scale.z};
		const Vector<T, 3> inv_scale{T(1.0) / t.scale.x, T(1.0) / t.scale.y, T(1.0) / t.scale.z};
		return {inv_trans, rot_inv, inv_scale};
	}

	Matrix<T, 4, 4> as_matrix() const noexcept
	{
		return Matrix<T, 4, 4>::make_scale(scale) * basic_quat<T>::make_mat4(rotation) * Matrix<T, 4, 4>::make_translation(translation);
	}

	Matrix<T, 4, 4> as_inverse_translation_rotation() const noexcept
	{
		auto m = mat4::transpose(basic_quat<T>::make_mat4(rotation));
		auto tv = Vector<T, 4>{translation, T(1.0)};
		m[3] = -(tv * m);
		m[3][3] =  T(1.0);
		return m;
	}

	Vector<T, 3> translation;
	basic_quat<T> rotation;
	Vector<T, 3> scale;
};

template <typename T, typename U>
constexpr auto operator *(const basic_transform<T>& t1, const basic_transform<U>& t2) noexcept
{
	basic_transform<T> xform;

	const auto l2 = Matrix<T, 4, 4>::make_scale(Vector<T, 3>{t2.scale}) *
		basic_quat<T>::make_mat4(basic_quat<T>{t2.rotation.x, t2.rotation.y, t2.rotation.z, t2.rotation.w});

	const Vector<T, 4> moved = Vector<T, 4>{t1.translation, T(0.0)} * l2;
	xform.translation = Vector<T, 3>{moved.x + T(t2.translation.x), moved.y + T(t2.translation.y), moved.z + T(t2.translation.z)};

	xform.rotation = t2.rotation * t1.rotation;
	xform.scale = Vector<T, 3>::scalar_mul(t1.scale, t2.scale);
	return xform;
}

template <typename T>
constexpr std::tuple<Vector<T, 3>, basic_quat<T>, Vector<T, 3>> decompose(Matrix<T, 4, 4> mat) noexcept
{
        const Vector<T, 4> t4 = mat.row(3u);
        const Vector<T, 3> translation = {t4.x, t4.y, t4.z};

        const Vector<T, 3> scale = {mat.row(0u).magnitude(), mat.row(1u).magnitude(), mat.row(2u).magnitude()};

        mat[0][0] /= scale.x;
        mat[0][1] /= scale.x;
        mat[0][2] /= scale.x;
        mat[1][0] /= scale.y;
        mat[1][1] /= scale.y;
        mat[1][2] /= scale.y;
        mat[2][0] /= scale.z;
        mat[2][1] /= scale.z;
        mat[2][2] /= scale.z;

        mat[0][3] = T(0);
        mat[1][3] = T(0);
        mat[2][3] = T(0);

        basic_quat<T> rotation;

        const auto trace = mat[0][0] + mat[1][1] + mat[2][2];
        T root = T(0);

        if(trace > T(0))
        {
                root = std::sqrt(trace + T(1));
                rotation.w = T(0.5) * root;
                root = T(0.5) / root;

                rotation.x = (mat[1][2] - mat[2][1]) * root;
                rotation.y = (mat[2][0] - mat[0][2]) * root;
                rotation.z = (mat[0][1] - mat[1][0]) * root;
        }
        else
	{
                static const size_t next[3] = {1, 2, 0};
                size_t i = 0;

                if(mat[1][1] > mat[0][0])
                        i = 1;

                if(mat[2][2] > mat[i][i])
                        i = 2;

                const auto j = next[i];
                const auto k = next[j];

                root = std::sqrt(mat[i][i] - mat[j][j] - mat[k][k] + T(1));

                rotation[i] = T(0.5) * root;
                root = T(0.5) / root;

                rotation.w = (mat[j][k] - mat[k][j]) * root;
                rotation[j] = (mat[i][j] + mat[j][i]) * root;
                rotation[k] = (mat[i][k] + mat[k][i]) * root;
        }

        return {translation, rotation, scale};
}

using Transform = basic_transform<float>;

}

template <typename T>
struct std::formatter<penumbra::basic_transform<T>>
{
	template <class ParseContext>
	constexpr ParseContext::iterator parse(ParseContext& ctx)
	{
		return ctx.begin();
	}

	template <class FmtContext>
	FmtContext::iterator format(const penumbra::basic_transform<T>& t, FmtContext& ctx) const
	{
		std::format_to(ctx.out(), "\n[\n");
		std::format_to(ctx.out(), "{}\n{}\n{}\n]", t.translation, t.rotation, t.scale);
		return ctx.out();
	}
};
