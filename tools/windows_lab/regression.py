"""Generate reproducible fixtures and compare the shared C code before/after."""
import argparse
from array import array
import html
import json
import math
from pathlib import Path
import struct
import subprocess
import wave
from zipfile import ZipFile
import zlib


def execute(*command, fail=False):
    result = subprocess.run([str(c) for c in command], capture_output=True)
    if (result.returncode != 0) != fail:
        raise AssertionError((command, result.returncode, result.stdout, result.stderr))
    return result.stdout


def free_format_384(source, target):
    """Create a 48 kHz, free-format test using 320 kb/s frames without a bit reservoir."""
    data = source.read_bytes()
    assert len(data) % 960 == 0
    result = bytearray()
    for i in range(0, len(data), 960):
        frame = bytearray(data[i:i+960])
        assert frame[0] == 255 and frame[1] & 0xfe == 0xfa
        assert frame[2] & 0xfe == 0xe4
        frame[2] &= 0x0d
        result.extend(frame)
        result.extend(bytes(1152 - 960))
    target.write_bytes(result)


def png(path, width, height, pixel):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    rows = bytearray()
    for y in range(height):
        rows.append(0)
        for x in range(width):
            rows.extend(pixel(x, y, width, height))
    header = struct.pack(">2I5B", width, height, 8, 6, 0, 0, 0)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
                     chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def subject(x, y, w, h):
    if 7*w//10 < x < 9*w//10 and h//3 < y < 2*h//3:
        c = 70 if (x//13+y//11)%2 else 230
        return c, c, 35, 255
    return 17, 21, 30, 255


def colors(x, y, w, h):
    return (220 if x < w//2 else 15, 180 if y < h//2 else 20,
            230 if x >= w//2 and y >= h//2 else 38, 255)


def pcm(path, seconds, rate, channels, style):
    data = array("h")
    for i in range(rate * seconds):
        t = i/rate
        if style == "instrument":
            value = 0.45 * math.sin(2*math.pi*277*t) + 0.21 * math.sin(2*math.pi*415.3*t)
        elif style == "pulse":
            value = 0.55 * math.exp(-5*(t%0.49)) * math.sin(2*math.pi*(105*t+2*math.sin(t)))
        elif style == "high-tone":
            value = 0.6 * math.sin(2*math.pi*12000*t)
        elif style == "pitch-tone":
            value = 0.6 * math.sin(2*math.pi*400*t)
        elif style == "preview-start":
            value = 0.6 * math.sin(2*math.pi*(300 if t < 1 else 700)*t)
        else:
            value = math.sin(2*math.pi*131*t) * (0.33 + 0.23*math.sin(t*29))
        data.append(int(29800*value))
        if channels == 2:
            data.append(int(24300*(value + 0.12*math.sin(2*math.pi*311.4*t))))
    with wave.open(str(path), "wb") as f:
        f.setparams((channels, 2, rate, 0, "NONE", ""))
        f.writeframes(data.tobytes())


def cstm(path):
    data = path.read_bytes()
    u32 = lambda p: struct.unpack_from("<I", data, p)[0]
    assert data[:4] == b"CSTM" and u32(12) == len(data)
    info = u32(0x18)
    stream = info+8+u32(info+12)
    assert data[stream] == 1
    channels = data[stream+2]
    rate, loop, frames, count, block_size, block_frames, _, _, pad = (
        struct.unpack_from("<9I", data, stream+4))
    samples = [[] for _ in range(channels)]
    start = u32(0x30)+32
    for b in range(count):
        total = min(block_frames, frames-b*block_frames)
        stride = pad if b+1 == count else block_size
        for ch in range(channels):
            offset = start + b*block_size*channels + ch*stride
            samples[ch].extend(struct.unpack_from("<" + str(total) + "h", data, offset))
    assert all(len(ch) == frames for ch in samples)
    return rate, loop, samples


def audio_report(path):
    rate, loop, samples = cstm(path)
    frames = len(samples[0])
    values = [v for channel in samples for v in channel]
    rms = math.sqrt(sum(v*v for v in values)/len(values))
    return {"bytes": path.stat().st_size, "rate": rate, "channels": len(samples),
            "duration_ms": round(1000*frames/rate, 2), "peak": max(map(abs, values)),
            "rms": round(rms, 2), "clips": sum(v in (-32768, 32767) for v in values),
            "seam_delta": max(abs(ch[-1]-ch[loop]) for ch in samples),
            "seam_slope_change": max(abs((ch[loop]-ch[-1])-(ch[-1]-ch[-2])) for ch in samples)}


def make_audition(path):
    rate, loop, samples = cstm(path)
    before = min(rate*3, len(samples[0]))
    after = min(rate*3, len(samples[0])-loop)
    tracks = [ch[-before:] + ch[loop:loop+after] for ch in samples]
    with wave.open(str(path.with_suffix(".wav")), "wb") as f:
        f.setparams((len(tracks), 2, rate, 0, "NONE", ""))
        f.writeframes(array("h", (v for frame in zip(*tracks) for v in frame)).tobytes())
    track = tracks[0]
    points = []
    for i in range(400):
        block = track[i*len(track)//400:(i+1)*len(track)//400]
        low, high = min(block), max(block)
        points.append(f"M{i} {30+low*26/32768:.2f}V{30+high*26/32768:.2f}")
    seam = before*400/(before+after)
    return (f'<svg viewBox="0 0 400 60"><path fill="none" stroke="#1d729a" d="{"".join(points)}"/>'
            f'<path stroke="#d83" d="M{seam} 0V60"/></svg>')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--lab", required=True, type=Path)
    parser.add_argument("--ffmpeg", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--audio", type=Path, help="Add a user supplied MP3 or OGG to the comparison")
    parser.add_argument("--start-ms", type=int, default=1000)
    parser.add_argument("--end-ms", type=int, default=11000)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    lab = lambda *v, **kw: execute(args.lab.resolve(), *v, **kw).decode()
    ffmpeg = lambda *v: execute(args.ffmpeg.resolve(), "-hide_banner", "-loglevel", "error", "-y", *v)
    rgb = lambda p: ffmpeg("-i", p, "-f", "rawvideo", "-pix_fmt", "rgb24", "-")
    details = {}
    figures = []
    lab("crop-controls")
    for name, width, height, image in [
        ("asymmetric", 1200, 320, subject), ("portrait", 360, 900, colors),
        ("miniature", 3, 2, colors), ("landscape", 1920, 1250, colors),
        ("dark", 800, 600, lambda x,y,w,h: tuple(c//10 for c in colors(x,y,w,h)[:3])+(255,)),
        ("detail", 1000, 600, lambda x,y,w,h: ((x*29+y*17)%256, (x*9+y*37)%256, 39, 255)),
    ]:
        source = out/f"{name}.png"
        png(source, width, height, image)
        if name == "landscape":
            jpg = source.with_suffix(".jpg")
            ffmpeg("-i", source, "-frames:v", 1, jpg)
            source = jpg
        counts = []
        for mode in ("legacy", "auto"):
            dest = out/f"{name}-{mode}.png"
            details[dest.name] = lab("crop", source, dest, 400, 240, 0, 100, 50, 50, mode)
            pixels = rgb(dest)
            assert len(pixels) == 400*240*3
            counts.append(sum(pixels[i] > 105 and pixels[i+1] > 105 and pixels[i+2] < 60
                              for i in range(0, len(pixels), 3)))
        if name == "asymmetric":
            assert counts[1] > counts[0]
            details["asymmetric subject pixels"] = counts
        figures.append("<section><h2>"+name+"</h2><div>"+ "".join(
            f'<figure><figcaption>{label}</figcaption><img src="{path}"></figure>'
            for label, path in [("Original", source.name), ("0.2.11", f"{name}-legacy.png"),
                                ("New", f"{name}-auto.png")])+"</div></section>")
    photo = out/"asymmetric.png"
    portrait = out/"portrait.png"
    for mode in range(3):
        for zoom in (5, 100, 180, 250):
            dest = out/f"manual-{mode}-{zoom}.png"
            lab("crop", portrait, dest, 320, 240, mode, zoom, 0, 100, "manual")
            assert len(rgb(dest)) == 320*240*3
    figures.append('<section><h2>Bottom screen and manual framing</h2><div>'+
                   "".join(f'<figure><figcaption>{label}</figcaption><img src="manual-{mode}-100.png"></figure>'
                           for mode,label in enumerate(("Fill", "Whole", "Extend")))+"</div></section>")
    for label, lower in [("different", portrait), ("same", photo)]:
        folder = out/f"splash-{label}"
        folder.mkdir(exist_ok=True)
        package = out/f"splash-{label}.zip"
        details[package.name] = lab("splash", photo, lower, folder, package)
        expected = ("splash.bin", "splashbottom.bin", "preview.png", "icon.png", "info.smdh")
        with ZipFile(package) as z:
            assert tuple(z.namelist()) == expected and z.testzip() is None
            assert len(z.read("info.smdh")) == 0x36c0
            preview = rgb(folder/"preview.png")
            for screen, width in enumerate((400, 320)):
                record = z.read(expected[screen])
                assert len(record) == width*240*3
                for x in range(width):
                    for y in range(240):
                        a = (x*240+239-y)*3
                        b = ((screen*240+y)*400+x+(400-width)//2)*3
                        assert record[a:a+3] == preview[b:b+3][::-1]
        corrupted = out/"corrupted.zip"
        raw = bytearray(package.read_bytes())
        raw[1024] ^= 1
        corrupted.write_bytes(raw)
        lab("zip-verify", corrupted, *expected, fail=True)
    figures.append('<section><h2>Boot splash preview</h2><div><img src="splash-different/preview.png">'
                   '<img src="splash-same/preview.png"></div></section>')
    bad = out/"damaged.png"
    bad.write_bytes(b"invalid image")
    lab("splash", photo, bad, out, out/"bad.zip", fail=True)
    assert not (out/"bad.zip").exists()
    lab("crop", photo, out/"absent"/"bad.png", 320, 240, 0, 100, 50, 50, "auto", fail=True)
    for allocation in (0, 1, 8):
        recovery = out/f"png-recovery-{allocation}.png"
        lab("png-oom", recovery, allocation)
        assert len(rgb(recovery)) == 64*64*3
    lab("zip", out/"bad.zip", out, "missing.bin", fail=True)
    assert not (out/"bad.zip").exists()
    details["limits"] = lab("limits")
    cases = []
    for name, rate, channels, codec, seconds, start in [
        ("instrument", 44100, 2, "mp3", 25, 1200),
        ("pulse", 32000, 1, "ogg", 24, 1000),
        ("voice-like", 22050, 1, "mp3", 24, 9000),
        ("late-vbr", 48000, 2, "mp3", 210, 195000),
        ("late-vorbis", 32000, 1, "ogg", 120, 106000),
    ]:
        source = out/f"{name}.{codec}"
        wav = source.with_suffix(".wav")
        pcm(wav, seconds, rate, channels, name if name in ("pulse", "instrument") else "voice-like")
        flags = ["-c:a", "libmp3lame", "-q:a", "1"] if codec == "mp3" else ["-c:a", "libvorbis", "-q:a", "3"]
        ffmpeg("-i", wav, *flags, source)
        cases.append((name, source, start, start+10000))
    if args.audio:
        cases.append(("custom", args.audio.resolve(), args.start_ms, args.end_ms))
    for name, source, start, end in cases:
        details[f"{name}-input"] = {"bytes": source.stat().st_size, "probe": lab("probe", source)}
        pair = []
        for legacy in (1, 0):
            label = "legacy" if legacy else "new"
            dest = out/f"{name}-{label}.bcstm"
            timing = lab("convert", source, dest, start, end, 350, 1, 4, legacy)
            details[dest.name] = audio_report(dest) | {"timing": timing, "validation": lab("bcstm", dest)}
            assert dest.stat().st_size <= 0x337000
            if not legacy and name != "custom":
                assert 9750 <= details[dest.name]["duration_ms"] <= 10000
            pair.append(f'<figure><figcaption>{label}</figcaption>{make_audition(dest)}'
                        f'<audio controls preload="none" src="{dest.with_suffix(".wav").name}"></audio></figure>')
        figures.append(f"<section><h2>{name} · audio seam</h2><div>{''.join(pair)}</div></section>")
    source = out/"late-vbr.mp3"
    long_cbr = out/"large.mp3"
    ffmpeg("-i", source, "-c:a", "libmp3lame", "-b:a", "320k", long_cbr)
    assert long_cbr.stat().st_size > 6_000_000
    full = out/"at-limit.bcstm"
    lab("convert", long_cbr, full, 60000, 180000, 0, 0, 4, 0)
    assert full.stat().st_size == 0x337000
    direct_zip = out/"direct-audio.zip"
    lab("zip-direct", direct_zip, out, "bgm.bcstm", full, 0)
    with ZipFile(direct_zip) as z:
        assert z.namelist() == ["bgm.bcstm"] and z.testzip() is None
        assert z.read("bgm.bcstm") == full.read_bytes()
    cancelled_zip = out/"aborted-audio.zip"
    lab("zip-direct", cancelled_zip, out, "bgm.bcstm", full, 65536, fail=True)
    assert not cancelled_zip.exists()
    details["larger input / bounded output"] = {
        "input_bytes": long_cbr.stat().st_size, "output_bytes": full.stat().st_size}
    bitrate_cases = {}
    for bitrate in (128, 256, 320):
        cbr = out/f"cbr-{bitrate}.mp3"
        ffmpeg("-i", out/"instrument.wav", "-c:a", "libmp3lame", "-b:a", f"{bitrate}k", cbr)
        target = cbr.with_suffix(".bcstm")
        probe = lab("probe", cbr)
        timing = lab("convert", cbr, target, 12000, 17000, 200, 0, 4, 0)
        assert audio_report(target)["duration_ms"] == 5000
        bitrate_cases[bitrate] = {"probe": probe, "conversion": timing}
    details["standard CBR bitrates"] = bitrate_cases
    frames = out/"cbr-raw.mp3"
    ffmpeg("-i", out/"instrument.wav", "-t", "5", "-ar", "48000", "-b:a", "320k",
           "-c:a", "libmp3lame", "-reservoir", "0", "-id3v2_version", "0", "-write_xing", "0", frames)
    free = out/"free-format-384.mp3"
    free_format_384(frames, free)
    target = free.with_suffix(".bcstm")
    probe = subprocess.run([str(args.lab.resolve()), "probe", str(free)], capture_output=True, text=True)
    conversion = subprocess.run([str(args.lab.resolve()), "convert", str(free), str(target),
                                 "1000", "3000", "200", "0", "4", "0"], capture_output=True, text=True)
    assert probe.returncode in (0, 1) and conversion.returncode in (0, 1)
    details["synthetic free-format MP3 at 384 kb/s"] = {
        "probe": probe.stdout, "conversion": conversion.stdout, "accepted": conversion.returncode == 0}
    if conversion.returncode == 0:
        assert audio_report(target)["duration_ms"] == 2000
    else:
        assert not target.exists()
    high_wav = out/"high-tone.wav"
    pcm(high_wav, 4, 48000, 1, "high-tone")
    high_ogg = high_wav.with_suffix(".ogg")
    ffmpeg("-i", high_wav, "-c:a", "libvorbis", "-q:a", "5", high_ogg)
    rms = []
    for baseline in (1, 0):
        target = out/f"high-tone-{baseline}.bcstm"
        lab("convert", high_ogg, target, 1000, 3000, 0, 0, 4, baseline)
        rms.append(audio_report(target)["rms"])
    assert rms[1] < rms[0]*0.12
    details["12 kHz aliased signal into 16 kHz, RMS before/after"] = rms
    manual = out/"manual-end.bcstm"
    lab("convert", source, manual, 195000, 201000, 0, 0, 4, 0)
    assert audio_report(manual)["duration_ms"] == 6000
    cancelled = out/"cancelled.bcstm"
    lab("convert", source, cancelled, 1000, 65000, 400, 0, 4, 0, 1000, 15, fail=True)
    assert not cancelled.exists()
    broken = out/"malformed.bcstm"
    broken.write_bytes(manual.read_bytes()[:4096])
    lab("bcstm", broken, fail=True)
    invalid_reference = bytearray(manual.read_bytes())
    struct.pack_into("<I", invalid_reference, 0x4c, 0xfffffff8)
    broken.write_bytes(invalid_reference)
    lab("bcstm", broken, fail=True)
    invalid_mp3 = out/"broken.mp3"
    invalid_mp3.write_bytes(b"not an MP3")
    lab("probe", invalid_mp3, fail=True)
    invalid_ogg = out/"broken.ogg"
    invalid_ogg.write_bytes(b"not Ogg Vorbis")
    lab("probe", invalid_ogg, fail=True)
    no_xing = out/"vbr-no-xing.mp3"
    ffmpeg("-i", out/"instrument.wav", "-c:a", "libmp3lame", "-q:a", "3",
           "-write_xing", "0", no_xing)
    no_xing_probe = lab("probe", no_xing)
    assert "approximate=0" in no_xing_probe
    assert 24950 <= int(no_xing_probe.split()[0].split("=")[1]) <= 25100
    details["VBR without Xing"] = no_xing_probe
    pitch_wav = out/"pitch-tone.wav"
    pcm(pitch_wav, 5, 32000, 1, "pitch-tone")
    pitch_ogg = pitch_wav.with_suffix(".ogg")
    ffmpeg("-i", pitch_wav, "-c:a", "libvorbis", "-q:a", "5", pitch_ogg)
    for speed in (250, 975, 1000, 1025, 2000):
        target = out/f"pitch-{speed}.bcstm"
        lab("convert", pitch_ogg, target, 1000, 3000, 0, 0, 4, 0, speed)
        rate, _, samples = cstm(target)
        data = samples[0]
        assert abs(len(data)/rate - 2000/speed) < 0.0001
        stable = data[400:-400]
        hz = rate*sum(a <= 0 < b for a,b in zip(stable, stable[1:]))/len(stable)
        assert abs(hz - 0.4*speed) < 2
        details[target.name] = {"frequency_hz": round(hz, 2), "seconds": len(data)/rate}
    marked = out/"preview-start.wav"
    pcm(marked, 4, 32000, 1, "preview-start")
    for kind, codec in [("ogg", "libvorbis"), ("mp3", "libmp3lame")]:
        sample = out/f"preview-start.{kind}"
        ffmpeg("-i", marked, "-c:a", codec, sample)
        for start, speed, expected in ((0, 1000, 300), (1200, 1250, 875)):
            capture = out/f"preview-{kind}-{start}.pcm"
            assert "cancelled=1" in lab("stream-preview", sample, capture,
                                        start, 3000, speed, 1, 4800)
            data = array("h", capture.read_bytes())[::2]
            assert len(data) == 4800
            segment = data[240:4400]
            rate = 16000
            hz = rate * sum(a <= 0 < b for a,b in zip(segment, segment[1:]))/len(segment)
            assert abs(hz-expected) < 8, (kind, start, hz, expected)
            details[capture.name] = {"first_section_hz": round(hz, 2), "cancelled": True}
        capture = out/f"preview-repeat-{kind}.pcm"
        assert "cancelled=1" in lab("stream-preview", sample, capture,
                                    0, 1200, 1000, 1, 51200)
        assert capture.stat().st_size == 51200*4
    for music in (0, 1):
        folder = out/f"theme-{music}"
        folder.mkdir(exist_ok=True)
        body = folder/"body_LZ.bin"
        lab("body", photo, portrait, body, music)
        packed = body.read_bytes()
        assert packed[0] == 0x11
        assert all(packed[i] == 0 for i in range(4, len(packed), 9))
        unpacked = b"".join(packed[i+1:i+9] for i in range(4, len(packed), 9))
        assert len(unpacked) == 0x80200 and unpacked[5] == music
        assert struct.unpack_from("<I", unpacked, 0x28)[0] == 0x40200
        if not music:
            visible = out/"home-crop-visible.png"
            lab("crop", photo, visible, 400, 240, 0, 100, 50, 50, "manual")
            displayed = rgb(visible)
            for y in (0, 30, 121, 239):
                for x in range(400):
                    u = x + 6
                    tile = ((y//8)*64 + u//8)*64 + (
                        (u&1) | ((y&1)<<1) | ((u&2)<<1) | ((y&2)<<2) |
                        ((u&4)<<2) | ((y&4)<<3))
                    r, g, b = displayed[(y*400+x)*3:(y*400+x)*3+3]
                    assert struct.unpack_from("<H", unpacked, 0x200+tile*2)[0] == (
                        (r&0xf8)<<8 | (g&0xfc)<<3 | b>>3)
        standard = ("preview.png", "icon.png", "info.smdh")
        for file in standard:
            (folder/file).write_bytes((out/"splash-different"/file).read_bytes())
        names = ("body_LZ.bin",) + standard
        if music:
            (folder/"bgm.bcstm").write_bytes(manual.read_bytes())
            names += ("bgm.bcstm",)
        package = out/f"theme-{music}.zip"
        lab("zip", package, folder, *names)
        with ZipFile(package) as z:
            assert z.testzip() is None and tuple(z.namelist()) == names
    (out/"metrics.json").write_text(json.dumps(details, indent=2), encoding="utf-8")
    (out/"comparison.html").write_text(
        '<meta charset="utf-8"><title>SHIELD Theme Maker · Windows lab</title>'
        '<style>body{font:16px system-ui;margin:30px;background:#101c2b;color:#edf7ff}'
        'div{display:flex;gap:16px;flex-wrap:wrap}figure{margin:0}figcaption{margin:8px 0}'
        'img,svg{width:min(390px,90vw);max-height:470px;object-fit:contain;display:block}'
        'audio{width:min(390px,90vw)}pre{overflow:auto;background:#263849;padding:14px}</style>'
        '<h1>SHIELD Theme Maker · Windows lab</h1>'+ "".join(figures) +
        "<h2>Measurements</h2><pre>" + html.escape(json.dumps(details, indent=2)) + "</pre>", encoding="utf-8")
    print(f"Passed. {out/'comparison.html'}")


if __name__ == "__main__":
    main()
