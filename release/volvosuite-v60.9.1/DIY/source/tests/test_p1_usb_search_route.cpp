#include "P1UsbSearchRoute.h"

#include <cassert>

int main() {
    using p1_usb_search_route::Engine;
    Engine selected = Engine::Shuffled3;
    assert(p1_usb_search_route::select("{\"op\":\"p1start\"}", false,
                                       selected));
    assert(selected == Engine::Depth);
    assert(p1_usb_search_route::select("{\"op\":\"p1start0\"}", false,
                                       selected));
    assert(selected == Engine::Depth);
    assert(p1_usb_search_route::select("{\"op\":\"p1resume\"}", true,
                                       selected));
    assert(selected == Engine::Shuffled3);
    assert(p1_usb_search_route::select(
        "{\"searchProfile\":\"shuffled3\"}", false, selected));
    assert(selected == Engine::Depth);
    assert(p1_usb_search_route::select(
        "{\"op\":\"p1start0\",\"searchProfile\":\"shuffled3\"}",
        false, selected));
    assert(selected == Engine::Depth);
    assert(p1_usb_search_route::select(
        "{\"op\":\"p1resume\",\"searchProfile\":\"shuffled3\"}",
        true, selected));
    assert(selected == Engine::Shuffled3);
    assert(p1_usb_search_route::select(
        "{\"searchProfile\":\"depth\"}", true, selected));
    assert(selected == Engine::Depth);
    assert(!p1_usb_search_route::select(
        "{\"searchProfile\":\"depth\",\"searchProfile\":\"shuffled3\"}",
        false, selected));
    assert(!p1_usb_search_route::select(
        "{\"searchProfile\":\"linear\"}", false, selected));
    assert(!p1_usb_search_route::select(
        "{\"searchProfile\":\"depth-extra\"}", false, selected));
    assert(p1_usb_search_route::select(
        "{\"note\":\"searchProfile: depth\",\"extra\":{\"searchProfile\":\"shuffled3\"}}",
        false, selected));
    assert(selected == Engine::Depth);
    assert(p1_usb_search_route::select(
        "{\"note\":\"searchProfile: depth\",\"extra\":{\"searchProfile\":\"depth\"}}",
        true, selected));
    assert(selected == Engine::Shuffled3);
    assert(!p1_usb_search_route::select(
        "{\"searchProfile\":\"depth\",}", false, selected));
    assert(!p1_usb_search_route::select(
        "{\"searchProfile\":\"depth\"", false, selected));
    assert(p1_usb_search_route::legacy_direct_op("p1start"));
    assert(p1_usb_search_route::legacy_direct_op("p1start0"));
    assert(p1_usb_search_route::legacy_direct_op("p1resume"));
    assert(!p1_usb_search_route::legacy_direct_op("p1depthstart"));
    assert(p1_usb_search_route::resume_op("p1resume"));
    assert(p1_usb_search_route::resume_op("p1depthresume"));
    assert(!p1_usb_search_route::resume_op("p1start0"));
}
