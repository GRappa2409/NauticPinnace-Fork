#include "WsClient.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Case-insensitive prefix (strncasecmp lives in different headers per platform).
static bool startsWithCi(const char *s, const char *prefix) {
    for (; *prefix; s++, prefix++) {
        char a = *s, b = *prefix;
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return false;
    }
    return true;
}

// Nothing the user typed may break out of its header line.
static bool headerSafe(const char *s) {
    for (; *s; s++) if ((unsigned char)*s <= ' ' || *s == 0x7F) return false;
    return true;
}

static void base64(const uint8_t *in, size_t n, char *out) {
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? in[i + 1] : 0) << 8 |
                           (i + 2 < n ? in[i + 2] : 0);
        *out++ = A[v >> 18 & 63];
        *out++ = A[v >> 12 & 63];
        *out++ = i + 1 < n ? A[v >> 6 & 63] : '=';
        *out++ = i + 2 < n ? A[v & 63] : '=';
    }
    *out = 0;
}

bool WsClient::open(const char *host, uint16_t port, const char *path, const char *token) {
    if (!headerSafe(host) || !headerSafe(path) || !headerSafe(token)) return false;
    _st = St::Http;
    _len = 0; _rxLen = _rxPos = 0; _lineLen = 0; _http = 0; _upgradeSeen = false;
    _headLen = 0; _headNeed = 2; _inMsg = false; _drop = false; _left = 0; _ctlLen = 0;

    uint8_t raw[16];
    for (int i = 0; i < 16; i += 4) { const uint32_t r = _t.random32(); memcpy(raw + i, &r, 4); }
    char key[25];
    base64(raw, 16, key);

    // In pieces, so that no buffer has to hold a token of unknown length.
    char h[256];
    int n = snprintf(h, sizeof(h), "GET %s HTTP/1.1\r\nHost: %s:%u\r\n", path, host, (unsigned)port);
    if (n < 0 || n >= (int)sizeof(h) || !_t.write((const uint8_t *)h, n)) return false;
    if (token[0]) {
        static const char A[] = "Authorization: Bearer ";
        if (!_t.write((const uint8_t *)A, sizeof(A) - 1) ||
            !_t.write((const uint8_t *)token, strlen(token)) ||
            !_t.write((const uint8_t *)"\r\n", 2)) return false;
    }
    n = snprintf(h, sizeof(h), "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                 "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: %s\r\n\r\n", key);
    return _t.write((const uint8_t *)h, n);
}

// The Sec-WebSocket-Accept hash is not checked: it guards against caches that
// answer an upgrade by replaying something, and "101" plus the Upgrade header
// from a server the user typed in is enough to tell a Signal K server from
// anything else on that port.
WsClient::Event WsClient::httpByte(char c) {
    if (c == '\r') return Event::None;
    if (c != '\n') {
        if (_lineLen < sizeof(_line) - 1) _line[_lineLen++] = c;   // the rest of a long line is not needed
        return Event::None;
    }
    _line[_lineLen] = 0;
    const bool empty = _lineLen == 0;
    _lineLen = 0;
    if (!_http) {
        const char *sp = strchr(_line, ' ');
        _http = startsWithCi(_line, "HTTP/1.") && sp ? atoi(sp + 1) : -1;
        return _http == 101 ? Event::None : fail(Event::Refused);
    }
    if (startsWithCi(_line, "upgrade:") && startsWithCi(_line + 8 + strspn(_line + 8, " "), "websocket"))
        _upgradeSeen = true;
    if (!empty) return Event::None;
    if (!_upgradeSeen) return fail(Event::ProtocolError);
    _st = St::Head;
    return Event::Open;
}

WsClient::Event WsClient::headDone() {
    _fin = _head[0] & 0x80;
    _op  = _head[0] & 0x0F;
    const uint8_t len7 = _head[1] & 0x7F;
    if (_headNeed == 2) {
        // Reserved bits belong to extensions we never offered; a server must
        // not mask.
        if ((_head[0] & 0x70) || (_head[1] & 0x80)) return fail(Event::ProtocolError);
        if (len7 >= 126) { _headNeed = len7 == 126 ? 4 : 10; return Event::None; }
        _left = len7;
    } else {
        _left = 0;
        for (int i = 2; i < _headNeed; i++) _left = _left << 8 | _head[i];
        if (_left >> 31) return fail(Event::ProtocolError);
    }
    _headLen = 0; _headNeed = 2;

    if (_op & 0x8) {                                            // control frame
        if (!_fin || _left > sizeof(_ctl)) return fail(Event::ProtocolError);
        _ctlLen = 0;
    } else if (_op == 0) {                                      // continuation
        if (!_inMsg) return fail(Event::ProtocolError);
    } else if (_op == 1 || _op == 2) {
        if (_inMsg) return fail(Event::ProtocolError);
        _inMsg = true; _len = 0; _drop = false; _msgIsText = _op == 1;
    } else return fail(Event::ProtocolError);
    if (!(_op & 0x8) && _len + _left >= _cap) _drop = true;     // one byte for the 0
    _st = St::Payload;
    return _left ? Event::None : frameDone();
}

WsClient::Event WsClient::frameDone() {
    _st = St::Head;
    switch (_op) {
        case 0x8:  sendFrame(0x8, _ctl, _ctlLen >= 2 ? 2 : 0); return fail(Event::Closed);
        case 0x9:  return sendFrame(0xA, _ctl, _ctlLen) ? Event::None : fail(Event::Closed);
        case 0xA:  return Event::None;
        default: break;
    }
    if (!_fin) return Event::None;
    _inMsg = false;
    if (_drop) { _dropped++; _len = 0; return Event::None; }
    _buf[_len] = 0;
    return _msgIsText ? Event::Text : Event::None;
}

WsClient::Event WsClient::poll() {
    for (;;) {
        if (_st == St::Dead || _st == St::Idle) return Event::Closed;
        if (_rxPos >= _rxLen) {
            const int n = _t.read(_rx, sizeof(_rx));
            if (n == 0) return Event::None;
            if (n < 0)  return fail(Event::Closed);
            _rxLen = n; _rxPos = 0; _bytesIn += (uint32_t)n;
        }
        Event e = Event::None;
        if (_st == St::Http) {
            e = httpByte((char)_rx[_rxPos++]);
        } else if (_st == St::Head) {
            _head[_headLen++] = _rx[_rxPos++];
            if (_headLen == _headNeed) e = headDone();
        } else {
            size_t n = (size_t)(_rxLen - _rxPos);
            if (n > _left) n = (size_t)_left;
            if (_op & 0x8) { memcpy(_ctl + _ctlLen, _rx + _rxPos, n); _ctlLen += (uint8_t)n; }
            else if (!_drop) { memcpy(_buf + _len, _rx + _rxPos, n); _len += n; }
            _rxPos += (int)n;
            _left  -= n;
            if (!_left) e = frameDone();
        }
        if (e != Event::None) return e;
    }
}

bool WsClient::sendFrame(uint8_t opcode, const uint8_t *p, size_t n) {
    uint8_t h[8];
    size_t hl = 0;
    h[hl++] = 0x80 | opcode;
    if (n < 126)          h[hl++] = 0x80 | (uint8_t)n;
    else if (n <= 0xFFFF) { h[hl++] = 0x80 | 126; h[hl++] = (uint8_t)(n >> 8); h[hl++] = (uint8_t)n; }
    else return false;                                          // nothing we send is that long
    const uint32_t m = _t.random32();
    uint8_t mask[4];
    memcpy(mask, &m, 4);
    memcpy(h + hl, mask, 4);
    hl += 4;
    if (!_t.write(h, hl)) return false;
    uint8_t chunk[128];
    for (size_t i = 0; i < n;) {
        size_t c = 0;
        for (; c < sizeof(chunk) && i < n; c++, i++) chunk[c] = p[i] ^ mask[i & 3];
        if (!_t.write(chunk, c)) return false;
    }
    return true;
}
