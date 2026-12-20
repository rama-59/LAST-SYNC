#pragma once

#include <algorithm>
#include <cmath>
#include <DirectXMath.h>

// SALの旧注釈名がlibstdc++のcharconv / chrono内部名と衝突するため解除します。
// DirectXMathが使用するSAL2注釈には影響しません。
#ifdef __valid
#undef __valid
#endif

// 描画SDKを読み込まず、既存SimpleMathと同じDirectXMath演算を使います。
// サーバーが使用するVector3 / Quaternionの操作だけを公開します。
struct Quaternion : public DirectX::XMFLOAT4
{
    Quaternion() noexcept : XMFLOAT4(0, 0, 0, 1) {}
    constexpr Quaternion(float _x, float _y, float _z, float _w) noexcept : XMFLOAT4(_x, _y, _z, _w) {}
    explicit Quaternion(DirectX::FXMVECTOR _value) noexcept { DirectX::XMStoreFloat4(this, _value); }
    operator DirectX::XMVECTOR() const noexcept { return DirectX::XMLoadFloat4(this); }
    void Normalize() noexcept { DirectX::XMStoreFloat4(this, DirectX::XMQuaternionNormalize(*this)); }
    void Inverse(Quaternion& _result) const noexcept
    {
        DirectX::XMStoreFloat4(&_result, DirectX::XMQuaternionInverse(*this));
    }
    static Quaternion CreateFromYawPitchRoll(float _yaw, float _pitch, float _roll) noexcept
    {
        return Quaternion(DirectX::XMQuaternionRotationRollPitchYaw(_pitch, _yaw, _roll));
    }
};

struct Vector3 : public DirectX::XMFLOAT3
{
    Vector3() noexcept : XMFLOAT3(0, 0, 0) {}
    constexpr Vector3(float _x, float _y, float _z) noexcept : XMFLOAT3(_x, _y, _z) {}
    explicit Vector3(float _value) noexcept : XMFLOAT3(_value, _value, _value) {}
    explicit Vector3(DirectX::FXMVECTOR _value) noexcept { DirectX::XMStoreFloat3(this, _value); }
    operator DirectX::XMVECTOR() const noexcept { return DirectX::XMLoadFloat3(this); }
    bool operator==(const Vector3& _other) const noexcept
    {
        return DirectX::XMVector3Equal(*this, _other);
    }
    Vector3 operator-() const noexcept { return Vector3(DirectX::XMVectorNegate(*this)); }
    Vector3& operator+=(const Vector3& _other) noexcept
    {
        DirectX::XMStoreFloat3(this, DirectX::XMVectorAdd(*this, _other));
        return *this;
    }
    Vector3& operator-=(const Vector3& _other) noexcept
    {
        DirectX::XMStoreFloat3(this, DirectX::XMVectorSubtract(*this, _other));
        return *this;
    }
    Vector3& operator*=(float _scale) noexcept
    {
        DirectX::XMStoreFloat3(this, DirectX::XMVectorScale(*this, _scale));
        return *this;
    }
    Vector3& operator/=(float _scale) noexcept
    {
        DirectX::XMStoreFloat3(this, DirectX::XMVectorScale(*this, 1.0f / _scale));
        return *this;
    }
    float Length() const noexcept { return DirectX::XMVectorGetX(DirectX::XMVector3Length(*this)); }
    float LengthSquared() const noexcept { return DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(*this)); }
    float Dot(const Vector3& _other) const noexcept { return DirectX::XMVectorGetX(DirectX::XMVector3Dot(*this, _other)); }
    Vector3 Cross(const Vector3& _other) const noexcept { return Vector3(DirectX::XMVector3Cross(*this, _other)); }
    void Normalize() noexcept { DirectX::XMStoreFloat3(this, DirectX::XMVector3Normalize(*this)); }
    static float DistanceSquared(const Vector3& _left, const Vector3& _right) noexcept
    {
        return DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(DirectX::XMVectorSubtract(_left, _right)));
    }
    static Vector3 Min(const Vector3& _left, const Vector3& _right) noexcept
    {
        return Vector3(DirectX::XMVectorMin(_left, _right));
    }
    static Vector3 Max(const Vector3& _left, const Vector3& _right) noexcept
    {
        return Vector3(DirectX::XMVectorMax(_left, _right));
    }
    static Vector3 Lerp(const Vector3& _left, const Vector3& _right, float _amount) noexcept
    {
        return Vector3(DirectX::XMVectorLerp(_left, _right, _amount));
    }
    static Vector3 Transform(const Vector3& _value, const Quaternion& _rotation) noexcept
    {
        return Vector3(DirectX::XMVector3Rotate(_value, _rotation));
    }
};

inline Vector3 operator+(const Vector3& _left, const Vector3& _right) noexcept
{
    return Vector3(DirectX::XMVectorAdd(_left, _right));
}
inline Vector3 operator-(const Vector3& _left, const Vector3& _right) noexcept
{
    return Vector3(DirectX::XMVectorSubtract(_left, _right));
}
inline Vector3 operator*(const Vector3& _left, const Vector3& _right) noexcept
{
    return Vector3(DirectX::XMVectorMultiply(_left, _right));
}
inline Vector3 operator*(const Vector3& _value, float _scale) noexcept
{
    return Vector3(DirectX::XMVectorScale(_value, _scale));
}
inline Vector3 operator*(float _scale, const Vector3& _value) noexcept { return _value * _scale; }
inline Vector3 operator/(const Vector3& _value, float _scale) noexcept
{
    return Vector3(DirectX::XMVectorScale(_value, 1.0f / _scale));
}
