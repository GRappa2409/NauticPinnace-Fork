#pragma once
// ============================================================================
// WsClient - a small WebSocket client (RFC 6455) for text messages.
//
// Written for the Signal K stream instead of pulling in a library: the usual
// Arduino WebSocket client is LGPL (THIRD-PARTY-NOTICES.md section 1 is long
// enough) and keeps its frame buffers in internal RAM, which is what runs out
// first on these boards. Here the caller owns the message buffer and can put
// it in PSRAM.
//
// No Arduino, no WiFi, no allocation in this file: bytes go in and out through
// WsTransport, so the protocol runs - and is tested - on a PC as well
// (sim/test_signalk.cpp). ws:// only, no TLS and no compression (neither is
// offered to the server).
// ============================================================================
#include <stddef.h>
#include <stdint.h>

struct WsTransport {
    virtual ~WsTransport() {}
    // > 0 bytes read, 0 nothing there right now, < 0 connection gone.
    virtual int  read(uint8_t *buf, size_t n) = 0;
    virtual bool write(const uint8_t *buf, size_t n) = 0;   // all or false
    virtual uint32_t random32() = 0;                        // key and masks
};

class WsClient {
public:
    enum class Event : uint8_t {
        None,        // nothing complete yet
        Open,        // the server accepted the upgrade
        Text,        // a whole text message: text(), length()
        Closed,      // the server closed, or the connection is gone
        Refused,     // HTTP answer other than 101, see httpStatus()
        ProtocolError,
    };

    // buf holds one message plus a terminating 0. A longer message is read
    // to its end and dropped (droppedMessages()), the connection stays.
    WsClient(WsTransport &t, char *buf, size_t bufSize) : _t(t), _buf(buf), _cap(bufSize) {}

    // Sends the upgrade request on a freshly connected transport. token may be
    // empty; it goes out as "Authorization: Bearer".
    bool open(const char *host, uint16_t port, const char *path, const char *token);
    // Call until it returns None. After Text the buffer is valid until the
    // next call.
    Event poll();
    bool sendText(const char *msg, size_t len) { return sendFrame(0x1, (const uint8_t *)msg, len); }
    bool ping()                                { return sendFrame(0x9, nullptr, 0); }

    const char *text()   const { return _buf; }
    size_t      length() const { return _len; }
    int         httpStatus() const { return _http; }
    uint32_t    droppedMessages() const { return _dropped; }
    uint32_t    bytesIn() const { return _bytesIn; }        // moves = the server is alive

private:
    enum class St : uint8_t { Idle, Http, Head, Payload, Dead };
    bool  sendFrame(uint8_t opcode, const uint8_t *p, size_t n);
    Event httpByte(char c);
    Event headDone();
    Event frameDone();
    Event fail(Event e) { _st = St::Dead; return e; }

    WsTransport &_t;
    char    *_buf;
    size_t   _cap;
    size_t   _len = 0;
    St       _st = St::Idle;
    uint8_t  _rx[512];                  // raw bytes from the transport
    int      _rxLen = 0, _rxPos = 0;
    uint32_t _bytesIn = 0, _dropped = 0;
    // HTTP answer
    char     _line[96];
    uint16_t _lineLen = 0;
    int      _http = 0;
    bool     _upgradeSeen = false;
    // Frame header and payload
    uint8_t  _head[10];
    uint8_t  _headLen = 0, _headNeed = 2;
    uint8_t  _op = 0;
    bool     _fin = false, _inMsg = false, _drop = false, _msgIsText = false;
    uint64_t _left = 0;
    uint8_t  _ctl[125];
    uint8_t  _ctlLen = 0;
};
