// ryx_touch.hpp — C++17, Windows 10/11.
// Multi-touch engine: raw evdev frames + humanized trajectories, sent over the
// emulator console. No adb, no shell, no guest process, no virtual-input flags.
#pragma once
#include "ryx_discovery.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace ryx {

class TouchEngine {
public:
    static constexpr int kMaxSlots = 10;

    TouchEngine(ConsoleLink* link, const Geometry& geo, uint64_t seed = 0)
        : link_(link), geo_(geo), rng_(seed) {
        geo_.resolve();
        if (timeBeginPeriod(1) == TIMERR_NOERROR) timer_active_ = true;
    }

    ~TouchEngine() {
        std::wstring ignored;
        if (link_ && link_->is_open()) release_all(&ignored);
        if (timer_active_) timeEndPeriod(1);
    }

    TouchEngine(const TouchEngine&) = delete;
    TouchEngine& operator=(const TouchEngine&) = delete;

    void set_human(bool on) { human_ = on; }
    void set_emit_pressure(bool on) { emit_pressure_ = on; }
    const Geometry& geometry() const { return geo_; }

    bool down(int slot, double x, double y, std::wstring* err = nullptr) {
        if (!valid_slot(slot, err)) return false;
        if (f_[slot].active) { set_err(err, L"slot already down"); return false; }
        if (!ensure_live(err)) return false;
        x = clamp_x(x); y = clamp_y(y);
        const auto [rx, ry] = geo_.to_raw(x, y);
        int tid = next_tid_++;
        if (next_tid_ > 60000) next_tid_ = 100;
        int major = rng_.irange(4, 9);
        int pressure = rng_.irange(50, 70);
        std::vector<Ev> evs;
        evs.push_back({kEvAbs, kAbsMtSlot, slot});
        evs.push_back({kEvAbs, kAbsMtTrackingId, tid});
        evs.push_back({kEvAbs, kAbsMtPositionX, rx});
        evs.push_back({kEvAbs, kAbsMtPositionY, ry});
        if (emit_pressure_) {
            evs.push_back({kEvAbs, kAbsMtTouchMajor, major});
            evs.push_back({kEvAbs, kAbsMtPressure, pressure});
        }
        if (active_count() == 0) evs.push_back({kEvKey, kBtnTouch, 1});
        evs.push_back({kEvSyn, kSynReport, 0});
        if (!link_->event_send(evs, err)) return false;
        Finger& f = f_[slot];
        f.active = true; f.x = x; f.y = y; f.tid = tid;
        f.pressure = pressure;
        return true;
    }

    bool move(int slot, double x, double y, std::wstring* err = nullptr) {
        if (!valid_slot(slot, err)) return false;
        if (!f_[slot].active) { set_err(err, L"slot is not down"); return false; }
        if (!ensure_live(err)) return false;
        return move_raw(slot, clamp_x(x), clamp_y(y), err);
    }

    bool up(int slot, std::wstring* err = nullptr) {
        if (!valid_slot(slot, err)) return false;
        if (!f_[slot].active) { set_err(err, L"slot is not down"); return false; }
        if (!ensure_live(err)) return false;
        return up_raw(slot, err);
    }

    bool release_all(std::wstring* err = nullptr) {
        if (!link_ || !link_->is_open()) {
            for (auto& f : f_) f.active = false;
            return true;
        }
        for (int s = 0; s < kMaxSlots; ++s) {
            if (!f_[s].active) continue;
            if (!up_raw(s, err)) return false;
        }
        return true;
    }

    bool tap(double x, double y, int hold_ms = 55, std::wstring* err = nullptr) {
        double lx = x + (human_ ? rng_.range(-0.8, 0.8) : 0.0);
        double ly = y + (human_ ? rng_.range(-0.8, 0.8) : 0.0);
        if (!down(0, lx, ly, err)) return false;
        int dwell = human_ ? std::clamp(hold_ms + rng_.irange(-8, 12), 24, 4000) : hold_ms;
        sleep_ms(std::max(1, dwell));
        if (human_ && rng_.unit() < 0.7) {
            std::wstring e2;
            move(0, lx + rng_.range(-0.7, 0.7), ly + rng_.range(-0.7, 0.7), &e2);
        }
        return up(0, err);
    }

    bool swipe(double x0, double y0, double x1, double y1, int duration_ms = 0,
               double curve = 0.0, double tremor = 1.0, std::wstring* err = nullptr) {
        if (f_[0].active) { set_err(err, L"slot 0 busy; release it first"); return false; }
        return stroke(0, x0, y0, x1, y1, duration_ms, curve, tremor, true, false, err);
    }

    // Move an already-held finger to a new point along a humanized path.
    // For aim corrections: down(0, from...,); glide(0, to_x, to_y, 90); ...; up(0).
    bool glide(int slot, double x, double y, int duration_ms = 0,
               double curve = 0.0, double tremor = 1.0, std::wstring* err = nullptr) {
        if (!valid_slot(slot, err)) return false;
        if (!f_[slot].active) { set_err(err, L"slot is not down"); return false; }
        return stroke(slot, f_[slot].x, f_[slot].y, x, y, duration_ms, curve, tremor,
                      false, true, err);
    }

    bool is_down(int slot) const {
        return slot >= 0 && slot < kMaxSlots && f_[slot].active;
    }

private:
    struct Finger {
        bool active = false;
        double x = 0.0, y = 0.0;
        int tid = 0;
        int pressure = 60;
    };

    bool valid_slot(int slot, std::wstring* err) const {
        if (slot < 0 || slot >= kMaxSlots) { set_err(err, L"slot out of range (0..9)"); return false; }
        return true;
    }

    double clamp_x(double x) const { return std::clamp(x, 0.0, (double)(geo_.display_w - 1)); }
    double clamp_y(double y) const { return std::clamp(y, 0.0, (double)(geo_.display_h - 1)); }

    int active_count() const {
        int n = 0;
        for (const auto& f : f_) if (f.active) ++n;
        return n;
    }

    bool ensure_live(std::wstring* err) {
        if (!link_) { set_err(err, L"no console link"); return false; }
        if (link_->is_open()) return true;
        if (!link_->reopen(err)) return false;
        // State is unknown across a transport gap: lift every slot we thought was down.
        auto stale = f_;
        for (auto& f : f_) f.active = false;
        bool any = false;
        for (int s = 0; s < kMaxSlots; ++s) {
            if (!stale[s].active) continue;
            any = true;
            std::vector<Ev> evs = {
                {kEvAbs, kAbsMtSlot, s},
                {kEvAbs, kAbsMtTrackingId, -1},
                {kEvSyn, kSynReport, 0},
            };
            link_->event_send(evs, nullptr);
        }
        if (any) {
            std::vector<Ev> evs = {{kEvKey, kBtnTouch, 0}, {kEvSyn, kSynReport, 0}};
            link_->event_send(evs, nullptr);
        }
        return true;
    }

    bool move_raw(int slot, double x, double y, std::wstring* err) {
        const auto [rx, ry] = geo_.to_raw(x, y);
        Finger& f = f_[slot];
        std::vector<Ev> evs;
        evs.push_back({kEvAbs, kAbsMtSlot, slot});
        evs.push_back({kEvAbs, kAbsMtPositionX, rx});
        evs.push_back({kEvAbs, kAbsMtPositionY, ry});
        if (emit_pressure_) {
            int p = f.pressure + rng_.irange(-7, 7) + (f.pressure < 58 ? 3 : (f.pressure > 78 ? -3 : 0));
            f.pressure = std::clamp(p, 30, 100);
            evs.push_back({kEvAbs, kAbsMtPressure, f.pressure});
        }
        evs.push_back({kEvSyn, kSynReport, 0});
        if (!link_->event_send(evs, err)) return false;
        f.x = x; f.y = y;
        return true;
    }

    bool up_raw(int slot, std::wstring* err) {
        std::vector<Ev> evs;
        evs.push_back({kEvAbs, kAbsMtSlot, slot});
        evs.push_back({kEvAbs, kAbsMtTrackingId, -1});
        f_[slot].active = false;
        if (active_count() == 0) evs.push_back({kEvKey, kBtnTouch, 0});
        evs.push_back({kEvSyn, kSynReport, 0});
        if (!link_->event_send(evs, err)) {
            f_[slot].active = true;
            return false;
        }
        return true;
    }

    bool stroke(int slot, double x0, double y0, double x1, double y1,
                int duration_ms, double curve, double tremor,
                bool fresh, bool keep_down, std::wstring* err) {
        if (!ensure_live(err)) return false;
        x0 = clamp_x(x0); y0 = clamp_y(y0); x1 = clamp_x(x1); y1 = clamp_y(y1);

        if (fresh) {
            if (human_) {
                x0 = clamp_x(x0 + rng_.range(-0.7, 0.7));
                y0 = clamp_y(y0 + rng_.range(-0.7, 0.7));
            }
            if (!down(slot, x0, y0, err)) return false;
            x0 = f_[slot].x; y0 = f_[slot].y;
            sleep_ms(human_ ? rng_.irange(10, 30) : 2);
            if (!f_[slot].active) return false;
        }

        const double dx = x1 - x0, dy = y1 - y0;
        const double dist = std::sqrt(dx * dx + dy * dy);
        if (dist < 0.25) {
            if (fresh && !keep_down) {
                sleep_ms(human_ ? rng_.irange(30, 60) : 10);
                return up(slot, err);
            }
            return true;
        }

        int dur = duration_ms;
        if (dur <= 0) {
            if (human_) {
                double base = std::clamp(55.0 + dist * 0.24, 55.0, 300.0);
                dur = (int)std::lround(base * rng_.range(0.90, 1.14));
            } else {
                dur = 150;
            }
        }
        dur = std::clamp(dur, 24, 5000);

        const double ux = dx / dist, uy = dy / dist;
        const double px = -uy, py = ux;  // left of travel
        double bow = curve;
        if (human_) {
            bow = (bow == 0.0) ? rng_.range(-0.06, 0.06) : bow + rng_.range(-0.015, 0.015);
        }
        const double c1off = bow * dist * (human_ ? rng_.range(0.85, 1.25) : 1.0);
        const double c2off = bow * dist * (human_ ? rng_.range(0.45, 0.85) : 0.7);
        const double c1x = x0 + dx / 3.0 + px * c1off, c1y = y0 + dy / 3.0 + py * c1off;
        const double c2x = x0 + dx * 2.0 / 3.0 + px * c2off, c2y = y0 + dy * 2.0 / 3.0 + py * c2off;
        const double warp = human_ ? rng_.range(0.86, 1.16) : 1.0;

        double amp = human_ ? tremor * std::min(2.1, 0.4 + dist * 0.0055) : 0.0;
        if (amp < 0.02) amp = 0.0;
        const double f1 = rng_.range(5.5, 8.5), f2 = rng_.range(11.0, 16.0), f3 = rng_.range(4.0, 7.0);
        const double ph1 = rng_.range(0.0, 6.283185307179586);
        const double ph2 = rng_.range(0.0, 6.283185307179586);
        const double ph3 = rng_.range(0.0, 6.283185307179586);

        const int n = std::max(1, (int)std::lround(dur / 8.0));
        std::vector<double> times(n);
        for (int i = 0; i < n; ++i) {
            double base = (double)dur * (i + 1) / n;
            if (i == n - 1) { times[i] = (double)dur; break; }
            double t = base + rng_.range(-1.4, 1.4);
            t = (i == 0) ? std::max(3.0, t) : std::max(times[i - 1] + 1.5, t);
            times[i] = t;
        }

        const auto t0 = Clock::now();
        for (int i = 0; i < n; ++i) {
            const double tms = times[i];
            const double u = std::clamp(tms / (double)dur, 0.0, 1.0);
            const double uw = std::pow(u, warp);
            const double s = uw * uw * (3.0 - 2.0 * uw);
            const double m = 1.0 - s;
            double bx = m * m * m * x0 + 3 * m * m * s * c1x + 3 * m * s * s * c2x + s * s * s * x1;
            double by = m * m * m * y0 + 3 * m * m * s * c1y + 3 * m * s * s * c2y + s * s * s * y1;
            if (amp > 0.0) {
                const double ts = tms / 1000.0;
                const double env = std::min(1.0, 0.15 + u * 8.0);
                const double lat = amp * (0.62 * std::sin(6.283185307179586 * f1 * ts + ph1) +
                                          0.28 * std::sin(6.283185307179586 * f2 * ts + ph2) +
                                          0.30 * rng_.noise());
                const double lon = amp * 0.5 * std::sin(6.283185307179586 * f3 * ts + ph3);
                bx += px * lat * env + ux * lon * env;
                by += py * lat * env + uy * lon * env;
            }
            wait_until(t0 + std::chrono::microseconds((long long)std::llround(tms * 1000.0)));
            if (!move(slot, clamp_x(bx), clamp_y(by), err)) {
                if (fresh && link_ && link_->is_open()) {
                    std::wstring e2;
                    up_raw(slot, &e2);
                }
                return false;
            }
        }

        if (fresh && !keep_down) {
            sleep_ms(human_ ? rng_.irange(8, 26) : 5);
            if (human_ && f_[slot].active) {
                double ax = clamp_x(f_[slot].x + rng_.range(-0.8, 0.8));
                double ay = clamp_y(f_[slot].y + rng_.range(-0.8, 0.8));
                std::wstring e2;
                move(slot, ax, ay, &e2);
            }
            return up(slot, err);
        }
        return true;
    }

    ConsoleLink* link_ = nullptr;
    Geometry geo_;
    Rng rng_;
    std::array<Finger, kMaxSlots> f_{};
    int next_tid_ = 100;
    bool human_ = true;
    bool emit_pressure_ = true;
    bool timer_active_ = false;
};

}  // namespace ryx
