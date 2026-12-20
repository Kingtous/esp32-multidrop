#pragma once
#include <stdint.h>

enum class Gesture { None, Tap, Double, Hold };

struct BootButton {
    bool raw = false, down = false, held = false, waiting = false;
    uint32_t change = 0, press = 0, release = 0;

    Gesture poll(bool input, uint32_t now, bool game) {
        if (raw != input) {
            raw = input;
            change = now;
        }
        if (raw != down && now-change >= 24) {
            down = raw;
            if (down) {
                press = now;
                held = false;
            } else if (!held) {
                if (game) return Gesture::Tap;
                if (waiting) {
                    waiting = false;
                    return Gesture::Double;
                }
                waiting = true;
                release = now;
            }
        }
        if (down && !held && now-press >= 1000) {
            held = true;
            waiting = false;
            return Gesture::Hold;
        }
        if (waiting && !raw && !down && now-release >= 280) {
            waiting = false;
            return Gesture::Tap;
        }
        return Gesture::None;
    }
};

enum class Page { Pet, Stats, Fishing };

struct Playground {
    Page page = Page::Pet;
    BootButton button;
    uint32_t action = 0, roundStart = 0, reaction = 0;
    unsigned streak = 0, best = 0;
    bool happy = false, caught = false, feedback = false;

    int fishX(uint32_t now) const {
        unsigned duration = 1700 - (streak > 12 ? 12 : streak)*80;
        unsigned phase = (now-roundStart) % (2*duration);
        if (phase > duration) phase = 2*duration-phase;
        return 16+208*phase/duration;
    }

    void tick(uint32_t now, bool pressed) {
        Gesture g = button.poll(pressed, now, page == Page::Fishing);
        if (g != Gesture::None) action = now;
        if (g == Gesture::Hold) {
            page = page == Page::Fishing ? Page::Pet : Page::Fishing;
            roundStart = now;
            streak = 0;
            happy = feedback = false;
        } else if (g == Gesture::Double) {
            page = Page::Pet;
            happy = true;
        } else if (g == Gesture::Tap) {
            if (page == Page::Fishing) {
                int x = fishX(now);
                caught = x >= 96 && x <= 144;
                streak = caught ? streak+1 : 0;
                if (streak > best) best = streak;
                roundStart = reaction = now;
                feedback = true;
            } else {
                happy = false;
                page = page == Page::Pet ? Page::Stats : Page::Pet;
            }
        }
        if (now-action >= 2400) happy = false;
        if (now-reaction >= 550) feedback = false;
        if (now-action >= 30000 && !button.down) page = Page::Pet;
    }
};
