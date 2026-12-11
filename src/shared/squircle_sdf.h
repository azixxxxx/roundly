#pragma once

#include <algorithm>
#include <cmath>

namespace roundly {

// CPU mathematical twin of HLSL sdSquircleL2 for invariant S1 checks & analytical gradients.
inline float sd_squircle_l2(
    float px,
    float py,
    float hx,
    float hy,
    float r,
    float n,
    float& outNx,
    float& outNy) noexcept {
    r = std::clamp(r, 0.0f, std::min(hx, hy));
    const float sgx = (px >= 0.0f) ? 1.0f : -1.0f;
    const float sgy = (py >= 0.0f) ? 1.0f : -1.0f;
    const float qx = std::fabs(px) - (hx - r);
    const float qy = std::fabs(py) - (hy - r);

    if (qx > 0.0f && qy > 0.0f) {
        if (n > 2.05f) {
            const double expN = static_cast<double>(std::clamp(n, 2.0f, 16.0f));
            const double qxd = std::max(1e-5, static_cast<double>(qx));
            const double qyd = std::max(1e-5, static_cast<double>(qy));
            const double qnx1 = std::pow(qxd, expN - 1.0);
            const double qny1 = std::pow(qyd, expN - 1.0);
            const double f = std::pow(qnx1 * qxd + qny1 * qyd, 1.0 / expN);
            const double scale = std::pow(std::max(f, 1e-4), 1.0 - expN);
            const double gx = qnx1 * scale;
            const double gy = qny1 * scale;
            const double gl = std::max(std::hypot(gx, gy), 1e-4);
            outNx = sgx * static_cast<float>(gx / gl);
            outNy = sgy * static_cast<float>(gy / gl);
            const float raw = static_cast<float>(f) - r;
            return (std::fabs(raw) < 0.5f * r) ? (raw / static_cast<float>(gl)) : raw;
        }
        const float l = std::hypot(qx, qy);
        const float invL = 1.0f / std::max(l, 1e-4f);
        outNx = sgx * (qx * invL);
        outNy = sgy * (qy * invL);
        return l - r;
    }

    if (qx > qy) {
        outNx = sgx;
        outNy = 0.0f;
    } else {
        outNx = 0.0f;
        outNy = sgy;
    }
    return std::max(qx, qy) - r;
}

} // namespace roundly
