#pragma once
// The Pi 5's power button as Linux sees it (0.6.23): an input device called pwr_button that
// sends KEY_POWER. The button on J2 is wired beside it, so both arrive here. Keystone reads it
// through /dev/input (the input group, which keystone-maintain.sh sees to) and logind is told
// to leave it alone, so Keystone decides what a press means (keystone/PowerKey.h).
// Anywhere else (the laptop, a Pi 4) there's no such device and poll() returns nothing.

#include <juce_core/juce_core.h>

#include <vector>

#if JUCE_LINUX
 #include <fcntl.h>
 #include <linux/input.h>
 #include <unistd.h>
 #include <cerrno>
#endif

class PowerKeyInput
{
public:
    ~PowerKeyInput() { close(); }

    struct Event { bool down; };

    // what happened since the last call; looks for the device every 10 s while it's missing
    std::vector<Event> poll (double now)
    {
        std::vector<Event> out;
       #if JUCE_LINUX
        if (fd < 0)
        {
            if (now - lastLook < 10.0) return out;
            lastLook = now;
            if (! open()) return out;
        }
        input_event ev[16];
        while (true)
        {
            const auto n = ::read (fd, ev, sizeof ev);
            if (n <= 0)
            {
                if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) close();
                break;
            }
            for (size_t i = 0; i < (size_t) n / sizeof (input_event); ++i)
                if (ev[i].type == EV_KEY && ev[i].code == KEY_POWER && ev[i].value != 2)
                    out.push_back ({ ev[i].value == 1 });
        }
       #else
        juce::ignoreUnused (now);
       #endif
        return out;
    }

    bool found() const { return fd >= 0; }
    juce::String problem;

private:
    int fd = -1;
    double lastLook = -100;

    bool open()
    {
       #if JUCE_LINUX
        for (int i = 0; i < 32; ++i)
        {
            const juce::File name ("/sys/class/input/event" + juce::String (i) + "/device/name");
            if (! name.existsAsFile() || name.loadFileAsString().trim() != "pwr_button") continue;
            const auto dev = "/dev/input/event" + juce::String (i);
            fd = ::open (dev.toRawUTF8(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) { problem = "can't open " + dev + " (Keystone needs the input group)"; return false; }
            problem = {};
            return true;
        }
        problem = "no power button device";
       #endif
        return false;
    }

    void close()
    {
       #if JUCE_LINUX
        if (fd >= 0) ::close (fd);
       #endif
        fd = -1;
    }
};
