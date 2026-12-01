// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// debug_seams_smoke — the debugger's three pure seams, with no CPU and no UI:
// DebugSession.h (breakpoints, amnesty, watch values, profile, history),
// WatchList.h and DisasmListing.h. The step tracker is proved against the real
// 6502 in `debugger_steps_smoke`.

#include "DebugSession.h"
#include "DisasmListing.h"
#include "StepBack.h"
#include "WatchList.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace pom1;
using namespace pom1::debug;

namespace {

uint8_t g_ram[0x10000];
const auto peek = [](uint16_t a) { return g_ram[a]; };

Regs at(uint16_t pc, uint8_t sp = 0xFD) { Regs r; r.pc = pc; r.sp = sp; return r; }

void breakpoints()
{
    Session s;
    assert(!s.armed() && "an idle debugger asks for nothing");

    // Two owners on the same address are two breakpoints.
    assert(s.setBreakpoint({0x0300, true, Cond::Always, 0, 0, 0, Owner::User}));
    assert(s.setBreakpoint({0x0300, true, Cond::Always, 0, 0, 0, Owner::Bench}));
    assert(s.state().count == 2 && s.armed());
    s.clearOwner(Owner::Bench);
    assert(s.state().count == 1 && s.state().first(Owner::User) && !s.state().first(Owner::Bench));

    assert(!s.offer(at(0x0301), 2, false, peek));
    assert(s.offer(at(0x0300), 2, false, peek));
    assert(s.state().stop == Stop::Breakpoint && s.state().stopAddress == 0x0300);

    // Disabled: kept in the list, never fires.
    Breakpoint off = *s.state().at(0x0300);
    off.enabled = false;
    s.setBreakpoint(off);
    assert(s.state().count == 1 && !s.armed());
    assert(!s.offer(at(0x0300), 2, false, peek));

    // A register condition, and passes to ignore: the third X==7 pass stops.
    Session c;
    Breakpoint b; b.address = 0x0400; b.cond = Cond::X; b.value = 7; b.ignore = 2;
    c.setBreakpoint(b);
    Regs r = at(0x0400);
    r.x = 6; assert(!c.offer(r, 2, false, peek));       // condition false: not a pass
    r.x = 7; assert(!c.offer(r, 2, false, peek));
    assert(!c.offer(r, 2, false, peek));
    assert(c.offer(r, 2, false, peek));
    assert(c.state().at(0x0400)->passes == 3);

    // The list is bounded, and says so.
    Session full;
    for (int i = 0; i < kMaxBreakpoints; ++i)
        assert(full.setBreakpoint({static_cast<uint16_t>(0x1000 + i * 0x101)}));
    assert(!full.setBreakpoint({0x9999}));
    for (int i = 0; i < kMaxBreakpoints; ++i)             // the page mask finds every one
        assert(full.offer(at(static_cast<uint16_t>(0x1000 + i * 0x101)), 2, false, peek));
    std::printf("[1] breakpoints: owners, conditions, pass counts, bounds\n");
}

void amnesty()
{
    // Resume ON a breakpoint: the instruction runs once, then the breakpoint is
    // live again.
    Session s;
    s.setBreakpoint({0x0300});
    assert(s.offer(at(0x0300), 2, false, peek));
    s.resume(at(0x0300));
    assert(!s.offer(at(0x0300), 2, false, peek) && "one execution of amnesty");
    assert(!s.offer(at(0x0303), 2, false, peek));
    assert(s.offer(at(0x0300), 2, false, peek) && "the loop came back: it fires again");

    // A tight self-loop (JMP *) is not pardoned forever.
    s.resume(at(0x0300));
    assert(!s.offer(at(0x0300), 2, false, peek));
    assert(s.offer(at(0x0300), 3, false, peek));

    // An interrupt taken AT the resume boundary runs its handler first; the
    // stopped instruction is offered again after the RTI and must still run.
    s.resume(at(0x0300, 0xFD));
    assert(!s.offer(at(0x0500, 0xFA), 2, true, peek));    // handler entry
    assert(!s.offer(at(0x0501, 0xFA), 2, false, peek));   // handler body
    assert(!s.offer(at(0x0300, 0xFD), 6, false, peek) && "back from the RTI: still pardoned");
    assert(!s.offer(at(0x0303, 0xFD), 2, false, peek));
    assert(s.offer(at(0x0300, 0xFD), 2, false, peek));

    // A breakpoint INSIDE that handler is not covered by the amnesty.
    Session h;
    h.setBreakpoint({0x0300});
    h.setBreakpoint({0x0501});
    h.resume(at(0x0300, 0xFD));
    assert(!h.offer(at(0x0500, 0xFA), 2, true, peek));
    assert(h.offer(at(0x0501, 0xFA), 2, false, peek));

    // Run-to: one shot, and it ends when a breakpoint gets there first.
    Session r;
    r.setBreakpoint({0x0310});
    r.armRunTo(at(0x0300), 0x0320);
    assert(r.state().stepping);
    assert(!r.offer(at(0x0300), 2, false, peek));
    assert(r.offer(at(0x0310), 2, false, peek) && r.state().stop == Stop::Breakpoint);
    assert(!r.state().stepping && "the breakpoint ended the run-to");
    r.armRunTo(at(0x0310), 0x0320);
    assert(!r.offer(at(0x0310), 2, false, peek));
    assert(r.offer(at(0x0320), 2, false, peek) && r.state().stop == Stop::RunTo);
    assert(!r.offer(at(0x0320), 2, false, peek) && "one shot");
    std::printf("[2] resume amnesty, interrupt at the boundary, run-to\n");
}

void watchValuesProfileHistory()
{
    Session s;
    assert(s.watchStops(0x0010, 0x55) && "no value condition: every access stops");
    s.setWatchValue(0x0010, 0x07);
    assert(!s.watchStops(0x0010, 0x05) && s.watchStops(0x0010, 0x07));
    assert(s.watchStops(0x0011, 0x05) && "another address is not conditioned");
    s.clearWatchValue(0x0010);
    assert(s.watchStops(0x0010, 0x05));

    // Profile: an instruction's cycles are charged to ITS address.
    s.setProfiling(true);
    assert(s.armed());
    s.offer(at(0x0300), 99, false, peek);      // 99: the cost of whatever ran before
    s.offer(at(0x0302), 2, false, peek);
    s.offer(at(0x0300), 5, false, peek);
    s.offer(at(0x0302), 2, false, peek);
    assert(s.visits()[0x0300] == 2 && s.visits()[0x0302] == 2);
    assert(s.cycles()[0x0300] == 4 && s.cycles()[0x0302] == 5);
    const std::string cg = callgrindText(s.visits(), s.cycles(), pageName);
    assert(cg.find("events: Cycles Visits") != std::string::npos);
    assert(cg.find("fn=page_03\n0x0300 4 2\n0x0302 5 2\n") != std::string::npos);
    s.resetProfile();
    assert(s.visits()[0x0300] == 0);
    s.setProfiling(false);
    assert(!s.armed());

    // History: a ring, oldest first.
    s.setHistory(true);
    for (unsigned i = 0; i < kHistorySize + 10; ++i)
        s.offer(at(static_cast<uint16_t>(0x1000 + i)), 2, false, peek);
    const std::vector<Regs> h = s.history();
    assert(h.size() == kHistorySize);
    assert(h.front().pc == 0x1000 + 10 && h.back().pc == 0x1000 + kHistorySize + 9);
    std::printf("[3] watch values, profile and callgrind, history ring\n");
}

void commands()
{
    Session s;
    using A = Session::Action;
    assert(s.apply(breakAt(0x0300), at(0), 0, peek) == A::None && s.state().count == 1);
    Command c; c.verb = Verb::StepOver;
    assert(s.apply(c, at(0x0300), 0xEA, peek) == A::SingleStep && !s.state().stepping);
    assert(s.apply(c, at(0x0300), 0x20, peek) == A::Run && s.state().stepping);
    s.cancelTransient();
    assert(!s.state().stepping);
    c.verb = Verb::SetPc;
    assert(s.apply(c, at(0x0300), 0, peek) == A::SetPc);
    assert(resumes(Verb::Continue) && resumes(Verb::RunTo) && !resumes(Verb::SetBreakpoint));
    static_assert(resumes(Verb::StepOut) && !resumes(Verb::SetPc), "");
    std::printf("[4] commands\n");
}

void stepBackRules()
{
    StepBackInputs ok;
    ok.rewindRecording = true; ok.frameBeforeNow = true;
    assert(stepBackRefusal(ok) == nullptr);
    ok.cards.add(CardId::Tms9918).add(CardId::Sid).add(CardId::Gen2).add(CardId::Aci);
    assert(stepBackRefusal(ok) == nullptr && "cards that only compute are no barrier");

    const auto refused = [&ok](auto&& change) {
        StepBackInputs in = ok;
        change(in);
        return stepBackRefusal(in) != nullptr;
    };
    assert(refused([](StepBackInputs& in) { in.rewindRecording = false; }));
    assert(refused([](StepBackInputs& in) { in.frameBeforeNow = false; }));
    assert(refused([](StepBackInputs& in) { in.keysSinceFrame = true; }));
    assert(refused([](StepBackInputs& in) { in.movieActive = true; }));
    assert(refused([](StepBackInputs& in) { in.tapeMoving = true; }));
    assert(refused([](StepBackInputs& in) { in.telemetryArmed = true; }));
    for (const CardId host : {CardId::MicroSD, CardId::Cffa1, CardId::Iec, CardId::WifiModem,
                              CardId::TerminalCard, CardId::A1IoRtc, CardId::Pr40})
        assert(refused([host](StepBackInputs& in) { in.cards.add(host); }));

    // The replay counts instructions and stops one short; nothing else is consulted.
    Session s;
    s.setBreakpoint({0x0300});
    s.setProfiling(true);
    s.beginReplay(false, 0);
    for (int i = 0; i < 5; ++i) assert(!s.offer(at(0x0300), 2, false, peek) && "a breakpoint does not stop a replay");
    assert(s.endReplay() == 5 && s.visits()[0x0300] == 0 && "nor does the profile see it");
    s.beginReplay(true, 4);
    for (int i = 0; i < 4; ++i) assert(!s.offer(at(0x0300), 2, false, peek));
    assert(s.offer(at(0x0302), 2, false, peek) && s.state().stop == Stop::StepBack);
    s.endReplay();
    assert(s.offer(at(0x0300), 2, false, peek) && s.state().stop == Stop::Breakpoint);
    std::printf("[4b] step back: refusal rules, replay counting\n");
}

void watchList()
{
    WatchList w;
    assert(w.add(0x0010, WatchEntry::Format::Byte));
    assert(!w.add(0x0010, WatchEntry::Format::Byte) && "no duplicate");
    assert(w.add(0x0010, WatchEntry::Format::Word) && "another format is another row");
    assert(w.add(0xD012, WatchEntry::Format::Binary));
    assert(w.text() == "0010/b,0010/w,D012/n");

    WatchList back;
    back.parse("0010/b,XYZ,0010/w,12345/b,D012/n,00FE/q");
    assert(back.text() == "0010/b,0010/w,D012/n" && "a malformed item costs only itself");

    std::memset(g_ram, 0, sizeof g_ram);
    g_ram[0x0010] = 0x34; g_ram[0x0011] = 0x12; g_ram[0xD012] = 0xA5;
    assert(WatchList::valueText(WatchEntry::Format::Byte, WatchList::read(w.entries()[0], g_ram)) == "$34");
    assert(WatchList::valueText(WatchEntry::Format::Word, WatchList::read(w.entries()[1], g_ram)) == "$1234");
    assert(WatchList::valueText(WatchEntry::Format::Binary, WatchList::read(w.entries()[2], g_ram)) == "%10100101");

    // A first reading is not a change; a change is highlighted, then fades.
    w.refresh(g_ram);
    assert(!WatchList::highlighted(w.entries()[0]));
    g_ram[0x0010] = 0x35;
    w.refresh(g_ram);
    assert(WatchList::highlighted(w.entries()[0]) && WatchList::highlighted(w.entries()[1]));
    assert(!WatchList::highlighted(w.entries()[2]));
    for (int i = 0; i < WatchList::kHighlightRefreshes; ++i) w.refresh(g_ram);
    assert(!WatchList::highlighted(w.entries()[0]));

    uint16_t a = 0;
    assert(WatchList::parseAddress("$0300", a) && a == 0x0300);
    assert(WatchList::parseAddress("ff", a) && a == 0x00FF);
    assert(!WatchList::parseAddress("", a) && !WatchList::parseAddress("12345", a) &&
           !WatchList::parseAddress("0x10", a));
    for (std::size_t i = 0; i < WatchList::kMax + 5; ++i) w.add(static_cast<uint16_t>(0x2000 + i), WatchEntry::Format::Byte);
    assert(w.entries().size() == WatchList::kMax);
    w.remove(0);
    assert(w.entries().size() == WatchList::kMax - 1);
    std::printf("[5] watch list: text form, values, change highlight\n");
}

void listing()
{
    // A fake program: lengths 3,2,1,3,… laid out from $0300.
    static uint8_t length[0x10000];
    std::memset(length, 1, sizeof length);
    const int lens[] = {3, 2, 1, 3, 2, 2, 1, 3};
    uint16_t pc = 0x0300;
    std::vector<uint16_t> starts;
    for (const int l : lens) { starts.push_back(pc); length[pc] = static_cast<uint8_t>(l); pc = static_cast<uint16_t>(pc + l); }
    const auto lengthOf = [](uint16_t a) { return static_cast<int>(length[a]); };

    // Three rows above the 6th instruction are instructions 3, 4 and 5.
    assert(listingStart(starts[5], 3, lengthOf) == starts[2]);
    const std::vector<uint16_t> rows = listingRows(starts[2], 4, lengthOf);
    assert(rows.size() == 4 && rows[0] == starts[2] && rows[3] == starts[5]);
    assert(listingStart(starts[5], 0, lengthOf) == starts[5]);
    assert(listingStart(0x0001, 5, lengthOf) <= 0x0001 && "never wraps below $0000");
    assert(listingRows(0xFFFE, 10, lengthOf).size() == 2 && "stops at $FFFF");
    std::printf("[6] listing rows\n");
}

} // namespace

int main()
{
    breakpoints();
    amnesty();
    watchValuesProfileHistory();
    commands();
    stepBackRules();
    watchList();
    listing();
    std::printf("debug_seams_smoke: OK\n");
    return 0;
}
