// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// P-LAB Apple-1 I/O Board & Real Time Clock emulation
// 65C22 VIA + ATMEGA32 MCU + DS3231 RTC
// https://p-l4b.github.io/A1-IO_RTC/

#ifndef A1IO_RTC_H
#define A1IO_RTC_H

#include "Peripheral.h"

#include <cstdint>
#include <ctime>
#include <array>
#include <string_view>

class A1IO_RTC : public pom1::Peripheral
{
public:
    std::string_view name() const override { return "A1-IO/RTC"; }

    static constexpr uint16_t kViaBase = 0x2000;
    static constexpr uint16_t kViaEnd  = 0x200F;

    A1IO_RTC();
    void reset() override;

    // VIA 65C22 register interface (called from Memory::memRead / memWrite)
    uint8_t readRegister(uint16_t address);

    /// Bumped every time the program uses the card's registers (or the card
    /// moves bytes with the host). Never serialised and never rewound: Step
    /// Back compares it with the value a rewind frame was stamped with, and
    /// refuses to replay a stretch in which the card was used.
    uint64_t hostTouches() const { return hostTouches_; }
private:
    uint64_t hostTouches_ = 0;
public:
    void    writeRegister(uint16_t address, uint8_t value);

    // Broadcast cycle tick (called from Memory::advanceCycles)
    void advanceCycles(int cycles);

    // UI snapshot (thread-safe copy for status window)
    struct Snapshot {
        // RTC values
        int hour = 0;
        int minute = 0;
        int second = 0;
        int day = 1;
        int month = 1;
        int year = 26;
        int tempRTC = 22;       // DS3231 built-in temperature
        int tempDS18B20 = 0;    // DS18B20 probe integer part
        int tempDS18B20dec = 0; // DS18B20 probe decimal part
        // Analog inputs (8 channels, 0-255)
        std::array<uint8_t, 8> analogInputs = {};
        // Digital inputs (4 channels, 0 or 1)
        std::array<uint8_t, 4> digitalInputs = {1, 1, 1, 1}; // pull-ups default
        // Digital outputs (16 bits from shift register)
        uint16_t digitalOutputs = 0;
        // Broadcast state
        int currentRegister = 0;
        bool strobeActive = false;
    };
    void copySnapshot(Snapshot& out) const;

    // Configurable analog/digital inputs (for UI sliders / external control)
    void setAnalogInput(int channel, uint8_t value);
    void setDigitalInput(int channel, uint8_t value);

    // Pin the RTC to a wall-clock instant (seconds since epoch) — the CLI's
    // `--rtc-freeze`. From then on the clock advances with EMULATED time
    // (advanceCycles), not the host's: a scripted run reads the same seconds
    // however fast or slow the host runs it. It used to set an offset from the
    // host clock, which kept ticking — under ThreadSanitizer the micro-test
    // t16_a1io_rtc took 50 s and read two different seconds. A snapshot
    // restore or reset() returns the card to the host clock, as before.
    void setOverrideTime(std::time_t target);

    // Movie time (see the .cpp): pinned to the movie's start, counting emulated
    // cycles, with no time zone. `wallClockReading()` is what to pin to when a
    // recording starts; a replay passes the value the movie carries.
    std::time_t wallClockReading() const;
    void setMovieTime(std::time_t wallClock, uint64_t cyclesSince = 0);
    void endMovieTime();

    // /IRQ line state. Real 65C22 keeps IFR bit 7 dynamically equal to
    // `(IFR & IER & 0x7F) != 0` — i.e., set whenever any IRQ source flag
    // (T1/T2/SR/CB1/CB2/CA1/CA2) is both raised in IFR and unmasked in
    // IER. We compute it on demand so writes to IFR/IER from the 6502
    // don't need to keep the master bit in sync (cf. sketchs/doc/Programming_TMS9918.md
    // §18 Bug N°2 — was previously a no-op because /INT wasn't routed).
    bool irqAsserted() const { return (ifr & ier & 0x7F) != 0; }

    // Snapshot round-trip: VIA 65C22 register file + timer state +
    // ATMEGA broadcast position + virtual register file (RTC, ADC, digital
    // I/O) + shift-register output state. The DS3231 wallclock anchor
    // (rtcOffsetSeconds) round-trips so a "frozen" RTC stays frozen.
    void serialize(pom1::SnapshotWriter& writer) const override;
    void deserialize(pom1::SnapshotReader& reader) override;

private:
    // --- VIA 65C22 registers ---
    uint8_t portB;          // $2000 - Port B (data bus to/from ATMEGA)
    uint8_t portA;          // $2001 - Port A (address/control bus)
    uint8_t ddrB;           // $2002 - Data Direction Register B
    uint8_t ddrA;           // $2003 - Data Direction Register A
    uint8_t t1LatchLo;     // $2006 - Timer 1 Latch Low
    uint8_t t1LatchHi;     // $2007 - Timer 1 Latch High
    uint8_t t2CounterLo;   // $2008 - Timer 2 Counter Low
    uint8_t t2CounterHi;   // $2009 - Timer 2 Counter High
    uint8_t shiftReg;       // $200A - Shift Register
    uint8_t acr;            // $200B - Auxiliary Control Register
    uint8_t pcr;            // $200C - Peripheral Control Register
    uint8_t ifr;            // $200D - Interrupt Flag Register
    uint8_t ier;            // $200E - Interrupt Enable Register

    // Timer 1 running state
    uint16_t t1Counter;
    bool     t1Running;

    // --- ATMEGA broadcast state ---
    // The ATMEGA continuously cycles through registers 0-23, broadcasting
    // each one with a STROBE pulse on Port A bit 7.
    static constexpr int kNumRegisters = 24;
    static constexpr int kStrobeCycles = 10;   // STROBE HIGH duration (cycles)
    static constexpr int kGapCycles = 90;      // gap between STROBEs (cycles)
    static constexpr int kRegisterPeriod = kStrobeCycles + kGapCycles; // 100 cycles per register

    int broadcastRegister;      // current register being broadcast (0-23)
    int broadcastCycleCounter;  // cycle counter within current register period
    bool strobeActive;          // true during STROBE HIGH phase
    bool strobeConsumed;        // true after first IRA read consumes STROBE

    // --- Virtual register file (ATMEGA) ---
    // Registers 0-5: RTC (hour, minute, second, day, month, year)
    // Register 6: DS3231 temperature
    // Register 7: DS18B20 integer part
    // Register 8: DS18B20 decimal part
    // Register 9: unused
    // Registers 10-17: analog inputs (8 channels)
    // Registers 18-19: unused
    // Registers 20-23: digital inputs (4 channels)
    std::array<uint8_t, 32> virtualRegisters;

    // RTC time offset: delta from host clock (allows setting RTC)
    int rtcOffsetSeconds;

    // setOverrideTime(): the clock is anchored to an instant and counts
    // emulated cycles from it instead of reading the host.
    bool        pinned = false;
    bool        zoneless = false;   // movie time: the anchor is a wall-clock reading
    std::tm*    brokenDown(std::time_t tt) const;
    std::time_t fromBrokenDown(std::tm tm) const;
    std::time_t pinnedAnchor = 0;
    uint64_t    pinnedCycles = 0;
    // The RTC's current instant, and setting it (the 6502 writing the DS3231).
    std::time_t rtcNow() const;
    void        setRtcNow(std::time_t t);

    // Analog inputs (configurable)
    std::array<uint8_t, 8> analogInputs;

    // Digital inputs (configurable, default pull-up = 1)
    std::array<uint8_t, 4> digitalInputs;

    // --- Shift register output (16 digital outputs) ---
    uint16_t digitalOutputs;
    uint8_t shiftOutHigh;   // last high byte written to SR
    bool shiftHighWritten;  // true after first SR write (waiting for low byte)

    // --- RTC write protocol ---
    // When CPU sets Port A bit 6 (RW), ATMEGA enters write mode:
    // reads register index from Port B, value from Port A lower bits
    bool rwModeActive;

    // --- Internal helpers ---
    void updateVirtualRegisters();
    bool advanceBroadcast(int cycles);   // true when it passed register 0
    uint8_t getBroadcastPortA() const;
    uint8_t getBroadcastPortB() const;
};

#endif // A1IO_RTC_H
