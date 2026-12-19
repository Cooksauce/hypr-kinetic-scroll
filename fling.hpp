#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace fling {

inline constexpr double pixelsPerUnit = 120.0 / 10.0;

struct Point {
    double x = 0, y = 0;

    Point operator+(Point p) const { return {x + p.x, y + p.y}; }
    Point operator-(Point p) const { return {x - p.x, y - p.y}; }
    Point operator*(double k) const { return {x * k, y * k}; }
    double dot(Point p) const { return x * p.x + y * p.y; }
    double speed() const { return std::max(std::abs(x), std::abs(y)); }
};

// Fit position against time over the three most recent Wayland scroll frames.
// Both axes of a diagonal scroll share one timestamp and one position.
class History {
    struct Sample {
        uint32_t ms;
        Point position;
    };
    std::array<Sample, 3> samples{};
    unsigned count = 0;

  public:
    static constexpr uint32_t idleMs = 100;

    void add(uint32_t ms, Point delta) {
        if (count && ms - samples[0].ms >= idleMs)
            count = 0;
        if (!count) {
            samples[0] = {ms, delta};
            count = 1;
            return;
        }
        if (ms != samples[0].ms) {
            samples[2] = samples[1];
            samples[1] = samples[0];
            samples[0].ms = ms;
            count = std::min(count + 1, 3u);
        }
        samples[0].position = samples[0].position + delta;
    }

    uint32_t ageMs(uint32_t stopMs) const {
        return count ? stopMs - samples[0].ms : idleMs;
    }

    // Start the clock at the last motion sample, not the later axis stop.
    // Leave at least 1 ms for the timer and never catch up a whole pause.
    int elapsedAtLift(uint32_t stopMs, int intervalMs) const {
        return std::min(static_cast<int>(std::min(ageMs(stopMs), idleMs)), intervalMs - 1);
    }

    Point velocity(uint32_t stopMs) const {
        if (count < 2 || ageMs(stopMs) >= idleMs)
            return {};

        // Pairwise differences give the least-squares slope without using
        // absolute clock values. Unsigned subtraction handles timestamp wrap.
        Point numerator;
        double denominator = 0;
        for (unsigned i = 0; i < count; ++i) {
            for (unsigned j = i + 1; j < count; ++j) {
                const double dt = (samples[i].ms - samples[j].ms) / 1000.0;
                numerator = numerator + (samples[i].position - samples[j].position) * dt;
                denominator += dt * dt;
            }
        }
        return numerator * (1.0 / denominator);
    }
};

// Chromium 157's PhysicsBasedFlingCurve model. Inputs and outputs are in
// Wayland axis units. Convert to Linux Chromium pixels only inside the curve.
class Curve {
    static constexpr double deceleration = 2.7559e-5 * 96 * 1e6; // px/s² at 96 dpi
    Point end;
    double p1x = 0.2, p1y = 1.0;

    static double cubic(double t, double a, double b) {
        const double u = 1 - t;
        return t * (3 * u * u * a + t * (3 * u * b + t));
    }

  public:
    Point launch;
    double duration = 0; // seconds

    Curve() = default;
    Curve(Point velocity, Point viewport, Point carry = {}) : launch(velocity + carry) {
        const Point v = launch * pixelsPerUnit;
        const double speed = v.speed();
        if (speed == 0 || !std::isfinite(speed) || velocity.speed() == 0)
            return;

        // Chromium expands the three-viewport bound along with a boosted fling.
        viewport = viewport * (launch.speed() / velocity.speed());
        const auto distance = [](double speed, double extent) {
            const double pixels = speed * speed / (2 * deceleration);
            return std::copysign(std::min(pixels, 3 * extent), speed);
        };
        const Point pixels{distance(v.x, viewport.x), distance(v.y, viewport.y)};
        const double travel = std::abs(v.x) > std::abs(v.y) ? pixels.x : pixels.y;
        if (travel == 0)
            return;

        end = pixels * (1 / pixelsPerUnit);
        duration = std::min(2.0, speed / 2300.0);
        // Match the release speed even when distance or duration is capped.
        const double slope = speed * duration / std::abs(travel);
        p1x = std::min(0.2, 1 / slope);
        p1y = std::min(1.0, 0.2 * slope);
    }

    Point position(double seconds) const {
        if (seconds <= 0)
            return {};
        if (seconds >= duration)
            return end;
        // The horizontal Bézier coordinate is elapsed time. Invert it before
        // evaluating the vertical (distance) coordinate.
        const double progress = seconds / duration;
        double lo = 0, hi = 1;
        for (int i = 0; i < 32; ++i) {
            const double t = (lo + hi) / 2;
            if (cubic(t, p1x, 0.55) < progress)
                lo = t;
            else
                hi = t;
        }
        return end * cubic((lo + hi) / 2, p1y, 1.0);
    }

    Point velocityAt(double seconds) const {
        if (seconds >= duration)
            return {};
        if (seconds < 0.001)
            return launch;
        return (position(seconds) - position(seconds - 0.001)) * 1000;
    }
};

// Like Chromium's FlingBooster, use the remaining speed to decide eligibility,
// but add the previous *launch* velocity so repeated flicks build speed.
class Booster {
    static constexpr double minFling = 350 / pixelsPerUnit;
    static constexpr double minScroll = 150 / pixelsPerUnit;
    Point previous;
    uint32_t lastMs = 0;
    bool moving = false;

  public:
    static constexpr uint32_t timeoutMs = 50;

    Booster() = default;
    Booster(const Curve& curve, double elapsed, uint32_t ms) : lastMs(ms) {
        const auto current = curve.velocityAt(elapsed);
        if (current.dot(current) >= minFling * minFling)
            previous = curve.launch;
    }

    void update(uint32_t ms, Point delta) {
        const uint32_t dt = ms - lastMs;
        const double minDistance = minScroll * dt / 1000;
        if (dt > timeoutMs || previous.dot(delta) <= 0 || (moving && delta.dot(delta) < minDistance * minDistance))
            previous = {};
        lastMs = ms;
        moving = true;
    }

    Point carry(uint32_t ms, Point velocity) const {
        if (!moving || ms - lastMs > timeoutMs || previous.dot(velocity) <= 0 || velocity.dot(velocity) < minFling * minFling)
            return {};
        return previous;
    }
};

} // namespace fling
