#include "fling.hpp"
#include <cassert>

using namespace fling;

int main() {
    History history;
    history.add(UINT32_MAX - 4, {0, 100});
    assert(history.velocity(0).speed() == 0);
    assert(history.elapsedAtLift(0, 8) == 5);
    history.add(0, {0.5, 0});
    history.add(0, {0, -1});
    history.add(13, {1.3, -2.6});
    const auto v = history.velocity(16);
    assert(history.elapsedAtLift(13, 8) == 0);
    assert(history.elapsedAtLift(16, 8) == 3);
    assert(history.elapsedAtLift(40, 8) == 7);
    assert(history.elapsedAtLift(40, 1) == 0);
    assert(std::abs(v.x - 100) < 1e-6 && std::abs(v.y + 200) < 1e-6);
    assert(history.velocity(113).speed() == 0);
    history.add(120, {0, 5});
    assert(history.velocity(121).speed() == 0);

    const Point size{1200, 900};
    const Curve slow({0, -50}, size), fast({0, -100}, size);
    assert(std::abs(fast.position(1e-5).y / 1e-5 + 100) < 0.1);
    assert(std::abs(fast.position(2).y - 4 * slow.position(2).y) < 1e-6);
    assert(std::abs(fast.position(2).y + 22.68) < 0.01);
    assert(std::abs(fast.duration - 1200.0 / 2300) < 1e-6);
    assert(Curve({}, size).position(1).speed() == 0);

    const Curve capped({1000, -800}, size);
    assert(capped.duration == 2);
    assert(capped.position(3).x == 300 && capped.position(3).y == -225);

    // Repeated flicks on a long document accumulate even beyond the normal
    // three-viewport bound. A swipe can last longer than the inter-frame timeout.
    const Point flick{0, 400};
    Curve chain(flick, size);
    for (int n = 2; n <= 4; ++n) {
        Booster next(chain, 0.15, 200);
        for (uint32_t ms = 210; ms <= 300; ms += 10)
            next.update(ms, {0, 4});
        chain = Curve(flick, size, next.carry(310, flick));
        assert(chain.launch.y == n * flick.y);
        assert(chain.position(2).y == n * 225);
    }

    Booster repeat(fast, 0.1, 10);
    repeat.update(20, {0, -1});
    assert(repeat.carry(30, {0, -100}).y == -100);
    assert(repeat.carry(30, {0, -5}).speed() == 0);
    assert(repeat.carry(30, {0, 100}).speed() == 0);
    assert(repeat.carry(80, {0, -100}).speed() == 0);
    for (Point cancel : {Point{0, 1}, Point{1, 0}, Point{0, -0.01}}) {
        auto interrupted = repeat;
        interrupted.update(30, cancel);
        interrupted.update(40, {0, -1});
        assert(interrupted.carry(50, {0, -100}).speed() == 0);
    }
    Booster tail(fast, fast.duration - 0.01, 10);
    tail.update(20, {0, -1});
    assert(tail.carry(30, {0, -100}).speed() == 0);

    for (double step : {0.008, 0.016, 0.033}) {
        Point last;
        for (double t = step; t < capped.duration + step; t += step) {
            auto p = capped.position(t);
            assert(p.x >= last.x && p.y <= last.y);
            last = p;
        }
        assert(last.x == 300 && last.y == -225);
    }
}
