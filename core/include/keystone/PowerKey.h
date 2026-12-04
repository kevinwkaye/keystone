#pragma once
// The power button (0.6.23): a push-to-make button on the Pi 5's J2 pads, wired beside the
// Pi's own power button. With the Pi off, a press turns it on (the Pi's own hardware does
// that). With Keystone running, Linux hands the presses to Keystone (logind is told to leave
// the power key alone) and this decides what they mean:
//   hold 2 s            shut down cleanly (straight away, without waiting for you to let go:
//                       the Pi forces itself off if the button is held 5 s)
//   three quick taps    Keystone's Wi-Fi off, so the Pi goes back onto your phone's hotspot
//   anything else       nothing, so a knock on the button can't stop the rig
//
// Pure logic, fed presses, releases and the time, so the tests can drive it.

namespace ks
{
class PowerKey
{
public:
    static constexpr double kShutdownHold = 2.0;
    static constexpr double kWarnHold = 0.6;     // long enough to say "keep holding"
    static constexpr double kTapMax = 0.5;       // a tap is shorter than this
    static constexpr double kTapGap = 0.8;       // and the next one starts within this
    static constexpr int kTapsForWifi = 3;

    enum class Action { None, Shutdown, WifiReset };
    enum class Stage { Idle, Holding, Done };

    void press (double now)
    {
        if (down) return;
        if (taps > 0 && now - lastRelease > kTapGap) taps = 0;
        down = true; downAt = now; fired = false;
    }

    Action release (double now)
    {
        if (! down) return Action::None;
        down = false;
        const bool tap = ! fired && now - downAt < kTapMax;
        lastRelease = now;
        if (! tap) { taps = 0; return Action::None; }
        if (++taps >= kTapsForWifi) { taps = 0; return Action::WifiReset; }
        return Action::None;
    }

    // call often (20 times a second is plenty); the hold fires from here
    Action tick (double now)
    {
        if (down && ! fired && now - downAt >= kShutdownHold) { fired = true; taps = 0; return Action::Shutdown; }
        if (! down && taps > 0 && now - lastRelease > kTapGap) taps = 0;
        return Action::None;
    }

    Stage stage (double now) const
    {
        if (! down) return Stage::Idle;
        if (fired) return Stage::Done;
        return now - downAt >= kWarnHold ? Stage::Holding : Stage::Idle;
    }

private:
    bool down = false, fired = false;
    double downAt = 0, lastRelease = -10;
    int taps = 0;
};
} // namespace ks
