#include "../src/boot_play.h"
#include <cassert>

int main() {
    Playground p;
    uint32_t t = 0xffffff80;
    auto run = [&](bool down, int ms) {
        for (int i=0;i<ms;i+=5,t+=5) p.tick(t,down);
    };
    run(true,15); run(false,350);
    assert(p.page == Page::Pet);
    run(true,80); run(false,400);
    assert(p.page == Page::Stats);
    run(true,60); run(false,100); run(true,70); run(false,100);
    assert(p.page == Page::Pet && p.happy);
    run(false,2500);
    assert(!p.happy);
    run(true,1150); run(false,500);
    assert(p.page == Page::Fishing && !p.feedback);
    run(true,200); run(false,100);
    assert(p.caught && p.streak == 1);
    run(true,60); run(false,100);
    assert(!p.caught && p.streak == 0 && p.best == 1);
    run(true,1200); run(false,500);
    assert(p.page == Page::Pet);
    run(true,100); run(false,400);
    assert(p.page == Page::Stats);
    run(false,30000);
    assert(p.page == Page::Pet);
}
