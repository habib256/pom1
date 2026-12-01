// debug_edit_decisions_smoke -- what a Memory Viewer edit is reported as.
// src/DebugEditDecisions.h is pure; the viewer's callback only calls it.
#include "DebugEditDecisions.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

int main()
{
    using namespace pom1::debugedit;

    // An edit that landed says nothing -- the common case must stay silent.
    static_assert(landed(0x41, 0x41), "");
    static_assert(!landed(0x41, 0x00), "");
    assert(editMessage(0x0300, 0x41, 0x41).empty());

    // Folded and at run time: a constexpr seam reads as uncovered otherwise.
    volatile uint8_t wanted = 0xC1, back = 0xC1;
    assert(landed(wanted, back));
    back = 0x00;
    assert(!landed(wanted, back));

    // An edit that did not land names the address, both bytes, and who answers.
    const std::string pia = editMessage(0xD012, 0xC1, 0x00);
    assert(pia.find("$D012") != std::string::npos);
    assert(pia.find("$C1") != std::string::npos && pia.find("$00") != std::string::npos);
    assert(pia.find("PIA") != std::string::npos);

    // The fixed parts of the map, at both ends of each range.
    volatile uint16_t a = 0xFF00;
    assert(std::strstr(whatAnswers(a), "Monitor"));
    assert(std::strstr(whatAnswers(0xFFFF), "Monitor"));
    assert(std::strstr(whatAnswers(0xD000), "PIA") && std::strstr(whatAnswers(0xD0FF), "PIA"));
    assert(std::strstr(whatAnswers(0xC100), "PROM") && std::strstr(whatAnswers(0xC1FF), "PROM"));
    assert(std::strstr(whatAnswers(0xC000), "cassette") && !std::strstr(whatAnswers(0xC0FF), "PROM"));
    // Everything else is not guessed at: which card depends on the machine.
    assert(std::strstr(whatAnswers(0xCC00), "card register"));
    assert(std::strstr(whatAnswers(0x9000), "card register"));
    assert(std::strstr(whatAnswers(0xD100), "card register"));

    std::puts("debug_edit_decisions_smoke: OK");
    return 0;
}
