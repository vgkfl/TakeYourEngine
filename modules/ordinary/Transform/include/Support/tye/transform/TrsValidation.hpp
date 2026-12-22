#pragma once
#include <Transform/include/Interface/tye/transform/TransformApi.h>
#include <cmath>
#include <limits>

namespace tye::transform {
// The same portable TRS acceptance and normalization used by the World owner.
// Unit float quaternions preserve their bits for author history and snapshots.
inline bool NormalizeTrs(TyeTransformTrsV3& value)noexcept{
    const auto finite=[](TyeTransformVec3V3 v){return std::isfinite(v.X)&&std::isfinite(v.Y)&&std::isfinite(v.Z);};
    if(!finite(value.Position)||!finite(value.Scale)||!std::isfinite(value.Rotation.X)||
        !std::isfinite(value.Rotation.Y)||!std::isfinite(value.Rotation.Z)||!std::isfinite(value.Rotation.W))return false;
    const auto& q=value.Rotation;
    const double lengthSquared=static_cast<double>(q.X)*q.X+static_cast<double>(q.Y)*q.Y+
        static_cast<double>(q.Z)*q.Z+static_cast<double>(q.W)*q.W;
    if(!std::isfinite(lengthSquared)||lengthSquared<1e-24)return false;
    if(std::abs(lengthSquared-1.)<=2.*std::numeric_limits<float>::epsilon())return true;
    const double inverseLength=1./std::sqrt(lengthSquared);
    value.Rotation.X*=inverseLength;value.Rotation.Y*=inverseLength;
    value.Rotation.Z*=inverseLength;value.Rotation.W*=inverseLength;return true;
}
} // namespace tye::transform
