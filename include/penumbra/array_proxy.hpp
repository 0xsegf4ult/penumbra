#pragma once

#include <penumbra/base.h>
#include <initializer_list>
#include <type_traits>
#include <utility>

namespace penumbra
{

template <typename T>
class array_proxy
{
public:
	constexpr array_proxy() noexcept : _data{nullptr}, _size{0} {}
	constexpr array_proxy(std::nullptr_t) noexcept : _data{nullptr}, _size{0} {}
	constexpr array_proxy(const T& value) noexcept : _data{&value}, _size{1} {}
	constexpr array_proxy(const T* ptr, usize count) noexcept : _data{ptr}, _size{count} {}

	template <usize arr_size>
	array_proxy(const T (&ptr)[arr_size] ) noexcept : _data{ptr}, _size{arr_size} {}

	array_proxy(const std::initializer_list<T>& list) noexcept : _data{list.begin()}, _size{list.size()} {}
	template <typename B = T, typename std::enable_if<std::is_const<B>::value, int>::type = 0>
	array_proxy(const std::initializer_list<typename std::remove_const<B>::type>& list) noexcept : _data{list.begin()}, _size{list.size()} {}

	template <typename V, typename std::enable_if<std::is_convertible<decltype(std::declval<V>().data()), T*>::value && std::is_convertible<decltype(std::declval<V>().size()), usize>::value>::type * = nullptr>
	array_proxy(const V& v) noexcept : _data{v.data()}, _size{v.size()} {}

	const T* begin() const noexcept
	{
		return _data;
	}

	const T* end() const noexcept
	{
		return _data + _size;
	}

	const T& front() const noexcept
	{	
		return *_data;
	}

	const T& back() const noexcept
	{
		return *(_data + _size - 1);
	}

	const T& operator[](usize index) const noexcept
	{
		return *(_data + index);
	}

	[[nodiscard]] bool empty() const noexcept
	{
		return _size == 0;
	}

	[[nodiscard]] usize size() const noexcept
	{
		return _size;
	}

	const T* data() const noexcept
	{
		return _data;
	}
private:
	const T* _data;
	usize _size;
};

}
