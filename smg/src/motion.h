// SPDX-License-Identifier: GPL-3.0-or-later
// A real controller's motion sensors (DualShock 4, DualSense, Switch Pro and others SDL knows) as the console reports its
// own. SDL: x right, y out of the face, z towards the player; the accelerometer reads +1 g upwards at rest. Console: x right,
// y away from the player, z up; the acceleration reads 1 g downwards at rest. The console also says how the pad is held,
// which the sensors do not: that is built up from the gyroscope and kept level by the accelerometer.
#pragma once

#include <cmath>

#include "nxrt/input_source.h"

namespace smg::motion {

constexpr float kGravity = 9.80665f, kTurn = 6.2831853f;
constexpr float kLevelling = 1.0f;   // how fast the accelerometer corrects the tilt, per second

class Fusion {
public:
    void reset() { *this = Fusion{}; }

    // SDL's readings (rad/s, m/s^2) and the seconds since the last call
    void add(const float gyro[3], const float accel[3], float dt, nxrt::hid::SixAxisSample& out) {
        const float a[3] = {-accel[0] / kGravity, accel[2] / kGravity, -accel[1] / kGravity};
        float w[3] = {gyro[0], -gyro[2], gyro[1]};
        const float g = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        const bool weighs = g > 0.7f && g < 1.3f;   // not being shaken: the reading shows which way is up
        if (!started_ && weighs) start(-a[0] / g, -a[1] / g, -a[2] / g);
        for (int i = 0; i < 3; i++) {
            angle_[i] += w[i] * dt / kTurn;
            out.accel[i] = a[i];
            out.gyro[i] = w[i] / kTurn;   // revolutions per second
            out.angle[i] = angle_[i];
        }
        out.at_rest = std::fabs(w[0]) + std::fabs(w[1]) + std::fabs(w[2]) < 0.05f && std::fabs(g - 1) < 0.05f;
        if (weighs) {
            float r[9];
            axes(r);
            const float up[3] = {-a[0] / g, -a[1] / g, -a[2] / g};
            const float want[3] = {r[2], r[5], r[8]};   // the world's up in the pad's axes, as far as known
            w[0] += kLevelling * (up[1] * want[2] - up[2] * want[1]);
            w[1] += kLevelling * (up[2] * want[0] - up[0] * want[2]);
            w[2] += kLevelling * (up[0] * want[1] - up[1] * want[0]);
        }
        turn(w[0] * dt, w[1] * dt, w[2] * dt);
        axes(out.direction);
    }

private:
    float q_[4] = {1, 0, 0, 0};   // w x y z, from the pad's axes to the world's
    float angle_[3] = {};
    bool started_ = false;

    // the pad's x, y and z axes in the world, three numbers each
    void axes(float out[9]) const {
        const float w = q_[0], x = q_[1], y = q_[2], z = q_[3];
        const float m[9] = {1 - 2 * (y * y + z * z), 2 * (x * y + w * z),     2 * (x * z - w * y),
                            2 * (x * y - w * z),     1 - 2 * (x * x + z * z), 2 * (y * z + w * x),
                            2 * (x * z + w * y),     2 * (y * z - w * x),     1 - 2 * (x * x + y * y)};
        for (int i = 0; i < 9; i++) out[i] = m[i];
    }

    void normalise() {
        const float n = std::sqrt(q_[0] * q_[0] + q_[1] * q_[1] + q_[2] * q_[2] + q_[3] * q_[3]);
        for (float& v : q_) v /= n;
    }

    // turned by these radians about its own axes
    void turn(float x, float y, float z) {
        const float a = q_[0], b = q_[1], c = q_[2], d = q_[3];
        q_[0] += 0.5f * (-b * x - c * y - d * z);
        q_[1] += 0.5f * (a * x + c * z - d * y);
        q_[2] += 0.5f * (a * y - b * z + d * x);
        q_[3] += 0.5f * (a * z + b * y - c * x);
        normalise();
    }

    // the shortest turn that puts the pad's up (x, y, z) on the world's
    void start(float x, float y, float z) {
        started_ = true;
        if (z < -0.999f) {   // face down
            q_[0] = 0, q_[1] = 1, q_[2] = 0, q_[3] = 0;
            return;
        }
        q_[0] = 1 + z, q_[1] = y, q_[2] = -x, q_[3] = 0;
        normalise();
    }
};

}  // namespace smg::motion
