#!/usr/bin/env python3
"""Update a display over WiFi from a computer, without its web interface.

    python3 wifi_update.py 192.168.8.104            (5B; --board 7b or 4)

For a display whose web page no longer loads because its internal memory is
nearly used up. A browser or curl then fails: they have up to 6 KB on the way
at once, and the display has to hold all of it. This program never has more
than two packets on the way and restarts the display first. If a Signal K
server runs on the same computer it is stopped meanwhile, so the display does
not need memory for that connection, and is started again in any case.

Standard library only. Needs Linux.
"""
import argparse, fcntl, json, os, select, shutil, socket, struct, subprocess, sys, termios, time
import urllib.request

PAGES = 'https://grappa2409.github.io/NauticPinnace-Fork/flash/'
SEGMENT, IN_FLIGHT = 1400, 2800
UNITS = ['signalk.socket', 'signalk.service']


def say(text):
    print(text, flush=True)


def request(ip, method, path, parts=(), ctype=None, timeout=20, progress=False):
    """One HTTP request. Returns (status, body); raises OSError when it fails."""
    total = sum(len(p) for p in parts)
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)      # a small window for the answer
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    s.settimeout(timeout)
    sent = 0
    try:
        host, _, port = ip.partition(':')
        s.connect((host, int(port or 80)))
        head = f'{method} {path} HTTP/1.1\r\nHost: {ip}\r\nConnection: close\r\n'
        if method == 'POST':
            head += f'Content-Length: {total}\r\n'
        if ctype:
            head += f'Content-Type: {ctype}\r\n'
        s.sendall((head + '\r\n').encode())
        shown, early = -10, False
        for part in parts:
            for i in range(0, len(part), SEGMENT):
                last = time.time()
                while True:                                      # wait for the acknowledgements
                    if select.select([s], [], [], 0)[0]:
                        early = True                             # an answer or a reset before the end
                        break
                    n = struct.unpack('i', fcntl.ioctl(s, termios.TIOCOUTQ, b'\0' * 4))[0]
                    if n + SEGMENT <= IN_FLIGHT:
                        break
                    if time.time() - last > timeout:
                        raise OSError('das Display nimmt keine Daten mehr an')
                    time.sleep(0.001)
                if early:
                    break
                piece = part[i:i + SEGMENT]
                s.sendall(piece)
                sent += len(piece)
                pct = sent * 100 // total
                if progress and pct >= shown + 10:
                    shown = pct - pct % 10
                    say(f'  {shown} %')
            if early:
                break
        data = b''
        while True:
            chunk = s.recv(2048)
            if not chunk:
                break
            data += chunk
            head, sep, body = data.partition(b'\r\n\r\n')
            if sep:
                for line in head.split(b'\r\n')[1:]:
                    k, _, v = line.partition(b':')
                    if k.strip().lower() == b'content-length' and len(body) >= int(v):
                        return int(head.split()[1]), body
        head, sep, body = data.partition(b'\r\n\r\n')
        if not sep:
            raise OSError('leere Antwort')
        return int(head.split()[1]), body
    except OSError as e:
        where = f' (nach {sent} von {total} Byte)' if total else ''
        raise OSError(f'{e}{where}') from None
    finally:
        s.close()


def info(ip, timeout=10):
    try:
        status, body = request(ip, 'GET', '/api/info', timeout=timeout)
        return json.loads(body) if status == 200 else None
    except (OSError, ValueError):
        return None


def show(title, i):
    if not i:
        say(f'{title}: keine Auskunft vom Display')
        return
    say(f'{title}: Version {i.get("version")}, läuft seit {i.get("uptimeS")} s, '
        f'Speicher {json.dumps(i.get("heap"))}, WLAN {json.dumps({k: v for k, v in (i.get("wifi") or {}).items() if k in ("rssi", "reconnects", "fixedIp")})}')


def restart(ip):
    """Restart the display and wait until it has settled."""
    say('Display wird neu gestartet, das dauert gut eine Minute ...')
    try:
        status, body = request(ip, 'POST', '/api/restart')
        if status != 200:
            say(f'  Neustart abgelehnt: {body.decode(errors="replace")}')
            return
    except OSError as e:
        say(f'  Neustart nicht möglich: {e}')
        return
    time.sleep(ARGS.settle)


def upload(ip, target, name, data):
    b = 'np' + os.urandom(8).hex()
    head = (f'--{b}\r\nContent-Disposition: form-data; name="update"; filename="{name}"\r\n'
            'Content-Type: application/octet-stream\r\n\r\n').encode()
    for n in range(1, 4):
        say(f'{name} wird übertragen ({len(data)} Byte), Versuch {n} ...')
        try:
            status, body = request(ip, 'POST', f'/api/ota?target={target}',
                                   (head, data, f'\r\n--{b}--\r\n'.encode()),
                                   f'multipart/form-data; boundary={b}', timeout=30, progress=True)
            text = body.decode(errors='replace')
            say(f'  Antwort: {text}')
            if status == 200 and json.loads(text).get('ok') is True:
                return True
        except (OSError, ValueError) as e:
            say(f'  abgebrochen: {e}')
        if n < 3:
            time.sleep(ARGS.pause)                               # a broken upload blocks the next for 10 s
            if target == 'fw':
                restart(ip)
    return False


def get(url):
    with urllib.request.urlopen(url, timeout=60) as r:
        return r.read()


def main(ip):
    base = ARGS.base + ARGS.board + '/'
    say('Dateien werden heruntergeladen ...')
    fw, web = get(base + 'firmware.bin'), get(base + 'index.html.gz')
    new = fw[48:80].split(b'\0')[0].decode(errors='replace')     # esp_app_desc_t.version
    say(f'Neue Version: {new}')
    try:
        request(ip, 'GET', '/api/logo-info')
    except OSError as e:
        say(f'FEHLER: Das Display antwortet unter {ip} nicht: {e}')
        return 1
    before = info(ip)
    show('Vorher', before)

    if not (before and before.get('version') == new and before.get('otaState') == 'valid'):
        restart(ip)
        show('Nach dem Neustart', info(ip))
        try:
            status, body = request(ip, 'GET', '/api/export', timeout=60)
            if status == 200 and json.loads(body):
                fd = os.open('display-sicherung.json', os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
                with os.fdopen(fd, 'wb') as f:
                    f.write(body)
                say('Einstellungen gesichert in display-sicherung.json')
        except (OSError, ValueError) as e:
            say(f'Einstellungen nicht gesichert ({e}). Das Update ändert sie nicht.')
        if not upload(ip, 'fw', 'firmware.bin', fw):
            say('FEHLER: Firmware nicht übertragen. Das Display läuft mit der alten Version weiter.')
            return 1
        say('Display startet neu und prüft sich, das dauert bis zu vier Minuten ...')
        end, now = time.time() + 300, None
        while time.time() < end:
            time.sleep(5)
            now = info(ip)
            if now and now.get('otaState') == 'valid':
                break
        show('Nach dem Update', now)
        if not now or now.get('version') != new:
            say('FEHLER: Die neue Version läuft nicht.')
            return 1
    if not upload(ip, 'webui', 'index.html.gz', web):
        say('FEHLER: Weboberfläche nicht übertragen. Starte das Programm einfach noch einmal.')
        return 1
    show('Zum Schluss', info(ip))
    say('FERTIG')
    return 0


if __name__ == '__main__':
    p = argparse.ArgumentParser(description='NauticPinnace-Display über WLAN aktualisieren')
    p.add_argument('ip')
    p.add_argument('--board', default='5b', choices=['5b', '7b', '4'])
    p.add_argument('--base', default=PAGES, help=argparse.SUPPRESS)
    p.add_argument('--settle', type=float, default=75, help=argparse.SUPPRESS)
    p.add_argument('--pause', type=float, default=12, help=argparse.SUPPRESS)
    ARGS = p.parse_args()
    running = []
    if shutil.which('systemctl'):
        running = [u for u in UNITS
                   if subprocess.run(['systemctl', 'is-active', '--quiet', u]).returncode == 0]
    code = 1
    try:
        if running:
            say('Signal K wird angehalten ...')
            subprocess.run(['sudo', 'systemctl', 'stop'] + running, check=True)
        code = main(ARGS.ip)
    except KeyboardInterrupt:
        say('Abgebrochen.')
    except (OSError, subprocess.CalledProcessError) as e:
        say(f'FEHLER: {e}')
    finally:
        if running:
            ok = subprocess.run(['sudo', 'systemctl', 'start'] + running).returncode == 0
            say('Signal K läuft wieder.' if ok else
                'Signal K startet nicht von selbst. Bitte eingeben: sudo systemctl start ' + ' '.join(running))
    sys.exit(code)
