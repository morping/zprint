#!/usr/bin/env python3
# Copyright (c) 2026 Mario Paja
# SPDX-License-Identifier: Apache-2.0
"""Host check of src/ipp.c against Apple's ipptool and raw HTTP requests."""
import http.client, os, pathlib, socket, struct, subprocess, tempfile, time
import xml.etree.ElementTree as ET

here = pathlib.Path(__file__).resolve().parent
PORT = 8632
URI = f'ipp://127.0.0.1:{PORT}/ipp/print'
d = pathlib.Path(tempfile.mkdtemp())
subprocess.run(['cc', '-g', '-Wall', '-Werror', '-fsanitize=address,undefined', f'-I{here.parent}/src',
                here / 'host.c', here.parent / 'src/ipp.c', here.parent / 'src/escl.c', '-lpthread', '-o', d / 'host'], check=True)
out = d / 'printed'
server = subprocess.Popen([d / 'host', str(PORT), out])
time.sleep(1)


def attr(tag, name, value):
    return struct.pack('>BH', tag, len(name)) + name.encode() + struct.pack('>H', len(value)) + value


def request(op, extra=b'', doc=b'', chunked=False):
    body = (struct.pack('>HHI', 0x200, op, 7) + b'\x01' + attr(0x47, 'attributes-charset', b'utf-8') +
            attr(0x48, 'attributes-natural-language', b'en') + attr(0x45, 'printer-uri', URI.encode()) +
            extra + b'\x03' + doc)
    h = http.client.HTTPConnection('127.0.0.1', PORT, timeout=10)
    if chunked:
        parts = [body[i:i + 1000] for i in range(0, len(body), 1000)]
        h.request('POST', '/ipp/print', iter(parts), {'Content-Type': 'application/ipp'}, encode_chunked=True)
    else:
        h.request('POST', '/ipp/print', body, {'Content-Type': 'application/ipp'})
    data = h.getresponse().read()
    assert struct.unpack('>I', data[4:8])[0] == 7
    return struct.unpack('>H', data[2:4])[0], data


try:
    suite = '/usr/share/cups/ipptool/get-printer-attributes.test'
    subprocess.run(['ipptool', '-t', URI, suite], check=True)
    # the media-col the iPhone sent, then a job like the iPhone's: Create-Job, Send-Document
    page = b'UNIRAST\0' + os.urandom(100000)
    for chunked in (False, True):
        out.unlink(missing_ok=True)
        status, data = request(5)
        assert status == 0
        job = data[data.index(b'job-id') + 8:][:4]
        status, _ = request(6, attr(0x21, 'job-id', job) + attr(0x22, 'last-document', b'\1') +
                            attr(0x49, 'document-format', b'image/urf'), page, chunked)
        assert status == 0, hex(status)
        assert out.read_bytes() == page
        status, data = request(9, attr(0x21, 'job-id', job))
        assert status == 0 and attr(0x23, 'job-state', struct.pack('>I', 9)) in data
    # Print-Job, then everything that must not reach the printer
    out.unlink()
    assert request(2, doc=page, chunked=True)[0] == 0 and out.read_bytes() == page
    out.unlink()
    assert request(2, doc=b'garbage' * 100)[0] == 0x40a
    assert request(2, attr(0x44, 'compression', b'gzip'), page)[0] == 0x40f
    assert request(2, attr(0x49, 'document-format', b'application/pdf'), page)[0] == 0x40a
    assert request(6, attr(0x21, 'job-id', struct.pack('>I', 999)), page)[0] == 0x406
    assert request(0x4000)[0] == 0x501
    assert not out.exists()
    h = http.client.HTTPConnection('127.0.0.1', PORT, timeout=10)
    h.request('GET', '/')
    assert h.getresponse().read() == b'ok 3 bad 0\n'
    # a document that stops half way ends the job as incomplete
    s = socket.create_connection(('127.0.0.1', PORT), timeout=5)
    body = (struct.pack('>HHI', 0x200, 2, 7) + b'\x01\x03' + page[:40000])
    s.sendall(b'POST /ipp/print HTTP/1.1\r\nContent-Length: 90000\r\n\r\n' + body)
    s.close()
    time.sleep(1)
    h = http.client.HTTPConnection('127.0.0.1', PORT, timeout=10)
    h.request('GET', '/')
    assert h.getresponse().read() == b'ok 3 bad 1\n'
    # AirScan: the sequence of a client, on one connection
    h = http.client.HTTPConnection('127.0.0.1', PORT, timeout=10)

    def web(method, path, body=None):
        h.request(method, path, body)
        r = h.getresponse()
        return r.status, r.getheader('Location'), r.read()

    for path in ('/eSCL/ScannerCapabilities', '/eSCL/ScannerStatus'):
        status, _, data = web('GET', path)
        assert status == 200
        ET.fromstring(data)

    def settings(**kw):
        values = dict(Width=2550, Height=3508, XOffset=0, YOffset=0, XResolution=300,
                      YResolution=300, ColorMode='RGB24')
        values.update(kw)
        inner = ''.join(f'<scan:{k}>{v}</scan:{k}>' for k, v in values.items())
        return ('<?xml version="1.0"?><scan:ScanSettings xmlns:scan="a" xmlns:pwg="b">'
                f'<pwg:Version>2.0</pwg:Version>{inner}</scan:ScanSettings>')

    for kw, window in (({}, '300 dpi 0 0 10200 14032'),
                       (dict(Width=9999, Height=100, XOffset=300, YOffset=600, XResolution=150,
                             YResolution=150), '150 dpi 1200 2400 9000 400')):
        status, location, _ = web('POST', '/eSCL/ScanJobs', settings(**kw))
        assert status == 201 and location.startswith('http://127.0.0.1'), (status, location)
        path = location[location.index('/eSCL'):]
        status, _, data = web('GET', path + '/NextDocument')
        assert status == 200 and len(data) == 100000 and window.encode() in data, data[:80]
        assert web('GET', path + '/NextDocument')[0] == 404
        status, _, data = web('GET', '/eSCL/ScannerStatus')
        assert b'<pwg:JobState>Completed<' in data
        assert web('DELETE', path)[0] == 200
    for bad in (settings(XResolution=600, YResolution=600), settings(ColorMode='Grayscale8'),
                settings(Width=0), settings(XOffset=4000000000), 'junk', ''):
        assert web('POST', '/eSCL/ScanJobs', bad)[0] == 409, bad
    status, location, _ = web('POST', '/eSCL/ScanJobs', settings())
    path = location[location.index('/eSCL'):]
    assert web('DELETE', path)[0] == 200 and web('GET', path + '/NextDocument')[0] == 404
    assert web('GET', '/eSCL/ScanJobs/0/NextDocument')[0] == 404
    assert web('GET', '/eSCL/nothing')[0] == 404
    # malformed input must only close that connection
    for bad in (b'GET /x HTTP/1.1\r\n\r\n', b'POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n',
                b'POST / HTTP/1.1\r\nContent-Length: 3\r\n\r\nabc', b'A' * 5000, os.urandom(3000)):
        s = socket.create_connection(('127.0.0.1', PORT), timeout=5)
        s.sendall(bad)
        s.shutdown(socket.SHUT_WR)
        try:
            while s.recv(1000):
                pass
        except ConnectionResetError:
            pass
        s.close()
    assert request(0xb)[0] == 0 and server.poll() is None
    print('OK')
finally:
    server.kill()
