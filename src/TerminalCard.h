// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// P-LAB Apple-1 Terminal Card emulation
// Bidirectional serial bridge: TCP server on localhost
// https://p-l4b.github.io/terminal/

#ifndef TERMINALCARD_H
#define TERMINALCARD_H

#include "POM1Build.h"
#include "SocketHandle.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

// SocketHandle.h already pulls the platform socket headers; desktop-only extras
// (addrinfo, poll, fcntl) are added here.
#if !POM1_IS_WASM
  #ifdef _WIN32
    #include <ws2tcpip.h>
  #else
    #include <sys/socket.h>
    #include <netinet/in.h>
    #include <arpa/inet.h>
    #include <netdb.h>
    #include <fcntl.h>
    #include <poll.h>
  #endif
#endif

#include "Peripheral.h"
#include "LockOrder.h"
#include <string_view>

/// P-LAB Apple-1 Terminal Card — bidirectional serial bridge.
/// Passive device: eavesdrops on $D012 display writes, injects keys into $D010.
/// Exposes a TCP server on localhost for external terminal connection.
class TerminalCard : public pom1::Peripheral
{
    // Test seam: lets terminal_card_injection_smoke drive the (private) incoming-byte
    // parser directly, with no live TCP socket. No production code uses this.
    friend struct TerminalCardTestAccess;

public:
    std::string_view name() const override { return "Terminal Card"; }
    std::string_view mutexLabel() const override { return "TerminalCard::cardMutex"; }

    static constexpr uint16_t kDefaultPort = 6502;

    TerminalCard();
    ~TerminalCard();

    void reset() override;

    /// Plug or unplug the card. The TCP listener follows this and nothing else.
    ///
    /// It used to be opened from reset(), unconditionally — so every POM1
    /// process and every test binary bound localhost:6502 whether or not the
    /// user had plugged the card (it is unplugged by default), a second core in
    /// the same process warned "failed to bind port 6502 (already in use?)",
    /// and terminal_card_smoke had to skip reset() altogether to avoid fighting
    /// a running POM1 — leaving the firmware defaults it restores unpinned.
    /// TelemetryPort next door has always opened its server only when enabled;
    /// this brings the Terminal Card in line.
    void setEnabled(bool enabled);
    bool isEnabled() const { return enabled.load(); }

    // Called from Memory::memWrite when address == 0xD012
    // Receives the RAW value (before & 0x7F) so 8-bit mode works
    void onDisplayWrite(uint8_t rawValue);

    /// Bumped every time the program uses the card's registers (or the card
    /// moves bytes with the host). Never serialised and never rewound: Step
    /// Back compares it with the value a rewind frame was stamped with, and
    /// refuses to replay a stretch in which the card was used.
    uint64_t hostTouches() const { return hostTouches_; }
private:
    uint64_t hostTouches_ = 0;
public:

    // Called from Memory::advanceCycles to poll for incoming TCP data
    void advanceCycles(int cycles);

    // Callback to inject a key into the Apple 1 keyboard
    // bool raw: true = bypass forced uppercase conversion
    using KeyInjector = std::function<void(char key, bool raw)>;
    void setKeyInjector(KeyInjector injector);

    // Thread-safe pending flags for actions that can't run inside advanceCycles
    std::atomic<bool> enabled{false};
    std::atomic<bool> resetPending{false};
    std::atomic<bool> hardResetPending{false};
    std::atomic<bool> clearScreenPending{false};
    std::atomic<bool> screenshotPending{false};
    bool consumeResetPending() { return resetPending.exchange(false); }
    bool consumeHardResetPending() { return hardResetPending.exchange(false); }
    bool consumeClearScreenPending() { return clearScreenPending.exchange(false); }
    bool consumeScreenshotPending() { return screenshotPending.exchange(false); }

    /// Posted by the main render thread once the PNG file has been written
    /// (or an attempt has failed). The string is drained from advanceCycles
    /// and emitted to the telnet client so the LLM that triggered ESC S
    /// receives the absolute path on the same connection.
    void setScreenshotResult(const std::string& absPath, bool ok);

    // Snapshot for UI display (thread-safe)
    struct Snapshot {
        bool serverListening = false;
        bool clientConnected = false;
        std::string clientAddress;
        uint16_t listenPort = kDefaultPort;
        bool uppercaseOutgoing = true;
        bool uppercaseIncoming = false;
        bool eightBitMode = false;
        bool injectionSuspended = false;
        uint32_t bytesSent = 0;
        uint32_t bytesReceived = 0;
    };
    void copySnapshot(Snapshot& out) const;

private:
    // Mode state (faithful to real firmware defaults)
    bool uppercaseOutgoing = true;    // CTRL-O: ON by default (Apple 1 convention)
    bool uppercaseIncoming = false;   // CTRL-I: OFF by default
    bool eightBitMode = false;        // CTRL-T: OFF by default
    /// 8-bit display: saw CR — emit CRLF when LF arrives or on next real char.
    bool eightBitPendingCr = false;
    /// CTRL-K hand-over: when true, incoming DATA bytes are dropped instead of
    /// injected into $D010/$D011, so the local keyboard drives the Apple 1 while
    /// the TCP session stays up. Control commands (incl. Ctrl-K itself) still
    /// bite, so a second Ctrl-K re-attaches. OFF by default (injection active).
    bool injectionSuspended = false;

    // Network — server socket + single client
    SocketHandle listenFd;
    SocketHandle clientFd;
    uint16_t listenPort = kDefaultPort;
    std::string clientAddress;

    // Outbound queue: a non-blocking socket can accept fewer bytes than asked
    // (or none, on EWOULDBLOCK). We append here and flush as the kernel buffer
    // drains, so multi-byte writes (banner, CRLF, screenshot string, ANSI
    // sequences, TELNET negotiation) are never truncated mid-stream.
    std::vector<uint8_t> outBuf;

    // Statistics
    uint32_t bytesSentCount = 0;
    uint32_t bytesReceivedCount = 0;

    // Cycle accumulator for polling (~1ms at 1 MHz)
    int pollCycleAccum = 0;

    // TELNET IAC state machine
    // SB/SB_IAC consume a subnegotiation body (IAC SB … IAC SE) so its payload
    // never leaks into the keyboard injector (mirrors WiFiModem's handling).
    enum class TelnetState { NORMAL, IAC, VERB, SB, SB_IAC };
    TelnetState telnetState = TelnetState::NORMAL;
    uint8_t telnetVerb = 0;

    // ESC-prefixed control alternates (workaround for macOS/BSD tty eating
    // Ctrl-T/Ctrl-O/Ctrl-R). True once an 0x1B has been received and we're
    // waiting for the next byte to decide intercept-vs-forward.
    bool escapePending = false;

    // Thread safety
    mutable pom1::RankedMutex<pom1::LockRank::Peripheral> cardMutex;

    // Screenshot result queue (filled by main render thread, drained by
    // advanceCycles). Separate mutex so the main thread never blocks on the
    // long-held cardMutex during socket I/O.
    pom1::RankedMutex<pom1::LockRank::PeripheralInner> screenshotResultMutex;
    std::string screenshotResultPending;

    // Callback
    KeyInjector keyInjector;

    // Internal helpers
    void startServer();
    void stopServer();
    void acceptClient();
    void disconnectClient();
    void pollClient();
    void flushOutbound();
    void sendToClient(const uint8_t* data, size_t len);
    void sendToClient(uint8_t byte);
    void processIncomingByte(uint8_t byte);
    void handleControlCommand(uint8_t byte);

#if !POM1_IS_WASM && defined(_WIN32)
    static bool winsockInitialized;
    static void initWinsock();
#endif
};

#endif // TERMINALCARD_H
