#pragma once
// FootswitchLogic, copied from Prism Patch's PedalControl (the house reference) with the
// pairEnabled switch from Quack. Turns plain press and release messages into taps, holds
// and two-switch combos, so any momentary footswitch works. No JUCE: it lives in the
// portable core so the Pi build shares it.

#include <algorithm>
#include <array>
#include <functional>

namespace ks
{
class FootswitchLogic
{
public:
    enum Event { Down, Tap, HoldStart, HoldEnd, ComboAB, ComboCD, ComboHoldAB, ComboHoldCD };
    std::function<void (int sw, Event)> onEvent;

    static constexpr double kHoldSeconds = 0.45, kComboWindow = 0.4, kWaitWindow = 0.2, kComboHoldSeconds = 1.0, kInstant = 0.025;
    // how long each switch is held before it counts as a hold: B (Gloss, Speckle's Hold) is quicker
    std::array<double, 4> holdSeconds { kHoldSeconds, 0.3, kHoldSeconds, kHoldSeconds };

    // Two switches count as together if the second lands within 400 ms of the first while the
    // first is still down (0.7.10, was 200 ms from 0.6.26 and 120 ms before): Kevin's report
    // showed his E and F landing 56 to 354 ms apart, and every one over 200 ms was lost. While
    // its partner can still join it, a switch's hold waits for the window to pass, so hold B
    // (0.3 s) can't start before A lands. A first switch already let go is a
    // tap of its own, so a quick A then B stays two presses.
    // A switch let go within 25 ms of its press is a footswitch sending the whole press at
    // once (a latching switch, a program change, or one that holds a press back until the
    // foot lifts), not a foot. Its tap waits out the window, so a partner landing in it still
    // makes E or F (0.6.28).
    // Combos a plugin doesn't use are switched off, so a quick A then B is two presses.
    std::array<bool, 2> pairEnabled { true, true };    // Keystone: E (A and B) tap tempo and the rigs, F (C and D) the mode

    void press (int sw, double now)
    {
        if (sw < 0 || sw > 3) return;
        // its last instant press is still waiting for a partner: that one was a tap after all
        if (waiting[(size_t) sw]) { waiting[(size_t) sw] = false; if (onEvent) onEvent (sw, Tap); }
        // a combo switch whose release never came (one sent in a one-message mode): a real
        // press on either of its switches means the feet have moved on, so let it go quietly
        if (ext[(size_t) (sw / 2)]) clearPair (sw / 2);
        // pressed again while still down: its release never came (a footswitch sending one
        // message per press, like a Chocolate Plus combo set to send A and B on release). Let
        // the old press go, ending any hold job, so the switch can never jam (0.6.10)
        if (down[(size_t) sw])
        {
            if (combo[(size_t) sw]) clearPair (sw / 2);
            else
            {
                const bool wasHeld = held[(size_t) sw];
                down[(size_t) sw] = false; held[(size_t) sw] = false;
                if (wasHeld && onEvent) onEvent (sw, HoldEnd);
            }
        }
        down[(size_t) sw] = true;
        held[(size_t) sw] = false;
        combo[(size_t) sw] = false;
        downAt[(size_t) sw] = now;

        const int partner = sw ^ 1;
        const bool partnerDown = down[(size_t) partner] && ! held[(size_t) partner] && now - downAt[(size_t) partner] < kComboWindow;
        const bool partnerWaiting = waiting[(size_t) partner] && now - waitAt[(size_t) partner] < kWaitWindow;
        if (pairEnabled[(size_t) (sw / 2)] && (partnerDown || partnerWaiting))
        {
            waiting[(size_t) partner] = false;
            combo[(size_t) sw] = combo[(size_t) partner] = true;
            comboAt[(size_t) (sw / 2)] = now;
            comboHeld[(size_t) (sw / 2)] = false;
            if (onEvent) onEvent (sw < 2 ? 0 : 2, sw < 2 ? ComboAB : ComboCD);
            return;
        }
        if (onEvent) onEvent (sw, Down);
    }

    // A footswitch with its own two-switch combos (the Chocolate Plus's E is A+B, F is C+D)
    // grabs a two-switch press and sends its own message in place of the two switches, so
    // the pair never arrives down together. A learnt combo message stands in for both: down
    // is both switches pressed at once, up is both let go, and holding it a second is the
    // combo hold, exactly as if the two switches had come through (0.6.8).
    void comboPress (int pair, double now)
    {
        if (pair < 0 || pair > 1 || ! pairEnabled[(size_t) pair]) return;
        const int a = pair * 2, b = a + 1;
        if (ext[(size_t) pair]) clearPair (pair);   // pressed again with no release in between
        // a switch already held for its own hold job stays that job
        if ((down[(size_t) a] && held[(size_t) a]) || (down[(size_t) b] && held[(size_t) b])) return;
        // one switch may have gone out on its own first: it joins the combo, as a real
        // two-switch press a touch apart would (its Down already went, its Tap won't)
        for (int sw : { a, b })
        {
            down[(size_t) sw] = true; held[(size_t) sw] = false; combo[(size_t) sw] = true; downAt[(size_t) sw] = now;
        }
        ext[(size_t) pair] = true;
        comboAt[(size_t) pair] = now;
        comboHeld[(size_t) pair] = false;
        if (onEvent) onEvent (a, pair == 0 ? ComboAB : ComboCD);
    }

    void comboRelease (int pair, double now)
    {
        if (pair < 0 || pair > 1 || ! ext[(size_t) pair]) return;
        tick (now);
        clearPair (pair);
    }

    void release (int sw, double now)
    {
        if (sw < 0 || sw > 3 || ! down[(size_t) sw]) return;
        tick (now);
        down[(size_t) sw] = false;
        if (combo[(size_t) sw]) return;
        if (! held[(size_t) sw] && now - downAt[(size_t) sw] < kInstant && pairEnabled[(size_t) (sw / 2)])
        {
            waiting[(size_t) sw] = true;
            waitAt[(size_t) sw] = now;
            return;
        }
        if (onEvent) onEvent (sw, held[(size_t) sw] ? HoldEnd : Tap);
    }

    void tick (double now)
    {
        for (int i = 0; i < 4; ++i)
            if (waiting[(size_t) i] && now - waitAt[(size_t) i] >= kWaitWindow)
            {
                waiting[(size_t) i] = false;
                if (onEvent) onEvent (i, Tap);
            }
        for (int pair = 0; pair < 2; ++pair)
        {
            const int a = pair * 2, b = a + 1;
            if (down[(size_t) a] && down[(size_t) b] && combo[(size_t) a] && combo[(size_t) b]
                && ! comboHeld[(size_t) pair] && now - comboAt[(size_t) pair] >= kComboHoldSeconds)
            {
                comboHeld[(size_t) pair] = true;
                if (onEvent) onEvent (a, pair == 0 ? ComboHoldAB : ComboHoldCD);
            }
        }
        for (int i = 0; i < 4; ++i)
            if (down[(size_t) i] && ! held[(size_t) i] && ! combo[(size_t) i]
                && now - downAt[(size_t) i] >= (pairEnabled[(size_t) (i / 2)] ? std::max (holdSeconds[(size_t) i], kComboWindow) : holdSeconds[(size_t) i]))
            {
                held[(size_t) i] = true;
                if (onEvent) onEvent (i, HoldStart);
            }
    }

    void reset() { down = {}; held = {}; combo = {}; comboHeld = {}; ext = {}; waiting = {}; }
    bool isDown (int sw) const { return down[(size_t) sw]; }
    // a two-switch press still on its way to its hold job: how long it's been down, else -1
    // (0.6.19, for the floor's progress bar)
    double comboHeldFor (int pair, double now) const
    {
        const int a = pair * 2, b = a + 1;
        if (pair < 0 || pair > 1 || ! (down[(size_t) a] && down[(size_t) b] && combo[(size_t) a] && combo[(size_t) b]) || comboHeld[(size_t) pair]) return -1;
        return std::max (0.0, now - comboAt[(size_t) pair]);
    }

private:
    void clearPair (int pair)
    {
        for (int sw = pair * 2; sw < pair * 2 + 2; ++sw) { down[(size_t) sw] = false; held[(size_t) sw] = false; }
        ext[(size_t) pair] = false;
    }

    std::array<bool, 4> down {}, held {}, combo {};
    std::array<bool, 2> ext {};   // the pair is down through a learnt combo message
    std::array<bool, 4> waiting {};   // an instant press whose tap waits to see if its partner follows
    std::array<double, 4> waitAt {};
    std::array<double, 4> downAt {};
    std::array<double, 2> comboAt {};
    std::array<bool, 2> comboHeld {};
};
} // namespace ks
