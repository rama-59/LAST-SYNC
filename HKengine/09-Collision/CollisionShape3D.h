#pragma once

#include "03-Math/Quaternion.h"
#include "03-Math/Vector.h"
#include "09-Collision/CollisionPrimitive3D.h"

/**
 * @brief 回転CubeとY軸形状の接触計算をまとめる名前空間です。
 */
namespace CollisionShape3D
{
    /**
     * @brief 回転CubeとCapsuleの接触情報を求めます。
     * @param[in] _cubeCenter Cubeの中心です。
     * @param[in] _cubeRotation Cubeの回転です。
     * @param[in] _cubeHalfExtents Cubeの半分の大きさです。
     * @param[in] _capsuleCenter Capsuleの中心です。
     * @param[in] _capsuleRadius Capsuleの半径です。
     * @param[in] _capsuleSegmentHalfLength Capsule中心線の半分の長さです。
     * @param[out] _result Cube側へ返す接触情報です。
     * @return 接触している場合はtrueです。
     */
    bool CheckObbCapsule(
        const Vector3& _cubeCenter,
        const Quaternion& _cubeRotation,
        const Vector3& _cubeHalfExtents,
        const Vector3& _capsuleCenter,
        float _capsuleRadius,
        float _capsuleSegmentHalfLength,
        CollisionResult3D& _result);

    /**
     * @brief 回転CubeとY軸Cylinderの接触情報を求めます。
     * @param[in] _cubeCenter Cubeの中心です。
     * @param[in] _cubeRotation Cubeの回転です。
     * @param[in] _cubeHalfExtents Cubeの半分の大きさです。
     * @param[in] _cylinderCenter Cylinderの中心です。
     * @param[in] _cylinderRadius Cylinderの半径です。
     * @param[in] _cylinderHalfHeight Cylinderの半分の高さです。
     * @param[out] _result Cube側へ返す接触情報です。
     * @return 接触している場合はtrueです。
     */
    bool CheckObbCylinder(
        const Vector3& _cubeCenter,
        const Quaternion& _cubeRotation,
        const Vector3& _cubeHalfExtents,
        const Vector3& _cylinderCenter,
        float _cylinderRadius,
        float _cylinderHalfHeight,
        CollisionResult3D& _result);
}
