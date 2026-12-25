"""Extract FMOD Studio 2.02 banks (Master/MX/sfx) into Street Rumble's self-contained fmod.pak + fmod.idx.

Pure Python, zero external dependencies (uses MIT Vorbis setup packets in fsb_vorbis_headers.py).
Works identically on Windows PC and ARM64 console during first-run preparation.
"""
from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

from fsb_vorbis_headers import SETUP_HEADERS

# Standard Ogg CRC-32 table (polynomial 0x04C11DB7, MSB-first, unreflected)
_OGG_CRC = []
for _i in range(256):
    _r = _i << 24
    for _ in range(8):
        _r = ((_r << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if (_r & 0x80000000) else (_r << 1) & 0xFFFFFFFF
    _OGG_CRC.append(_r)


def _ogg_crc(data: bytes) -> int:
    crc = 0
    tbl = _OGG_CRC
    for b in data:
        crc = ((crc << 8) ^ tbl[((crc >> 24) ^ b) & 0xFF]) & 0xFFFFFFFF
    return crc


def _ogg_page(packets: list[bytes], granule: int, serial: int, seq: int, header_type: int = 0) -> bytes:
    segs = bytearray()
    body = bytearray()
    for p in packets:
        n = len(p)
        while n >= 255:
            segs.append(255)
            n -= 255
        segs.append(n)
        body.extend(p)
    hdr = bytearray(struct.pack("<4sBBqIIIB", b"OggS", 0, header_type, granule, serial, seq, 0, len(segs)))
    hdr.extend(segs)
    page = bytes(hdr) + bytes(body)
    return page[:22] + struct.pack("<I", _ogg_crc(page)) + page[26:]


def parse_stdt(strings_bank: Path) -> dict[bytes, str]:
    sb = strings_bank.read_bytes()
    idx = sb.find(b"STDT")
    if idx < 0:
        raise ValueError(f"Missing STDT chunk in {strings_bank}")
    sz = struct.unpack_from("<I", sb, idx + 4)[0]
    stdt = sb[idx + 8 : idx + 8 + sz]
    ver = struct.unpack_from("<I", stdt, 0)[0]
    if ver != 1:
        raise ValueError(f"Unsupported STDT version {ver}")
    pos = 4
    n_nodes = struct.unpack_from("<H", stdt, pos)[0] // 2
    node_sz = struct.unpack_from("<H", stdt, pos + 2)[0]
    if node_sz != 8:
        raise ValueError(f"Unexpected STDT node size {node_sz}")
    pos += 4
    nodes = [struct.unpack_from("<II", stdt, pos + i * 8) for i in range(n_nodes)]
    pos += n_nodes * 8
    n_guids = struct.unpack_from("<H", stdt, pos)[0] // 2
    guid_sz = struct.unpack_from("<H", stdt, pos + 2)[0]
    if guid_sz != 16:
        raise ValueError(f"Unexpected STDT guid size {guid_sz}")
    pos += 4
    guids = [stdt[pos + i * 16 : pos + (i + 1) * 16] for i in range(n_guids)]
    pos += n_guids * 16
    # String table begins immediately after the 2-byte length prefix at `pos`
    str_base = pos + 2
    if stdt[str_base : str_base + 1] != b"b":
        alt = stdt.find(b"b\x00ank:/", pos)
        if alt >= 0:
            str_base = alt

    def read_cstr(off: int) -> str:
        if off == 0xFFFFFF:
            return ""
        end = stdt.find(b"\x00", str_base + off)
        if end < 0:
            end = len(stdt)
        return stdt[str_base + off : end].decode("utf-8", "replace")

    g2p: dict[bytes, str] = {}

    def walk(ni: int, prefix: str) -> None:
        w0, w1 = nodes[ni]
        so, val, cnt = w0 & 0xFFFFFF, w1 & 0xFFFFFF, (w1 >> 24) & 0xFF
        cur = prefix + (read_cstr(so) if so != 0xFFFFFF else "")
        if cnt == 0:
            if val < len(guids):
                g2p[guids[val]] = cur
        else:
            for k in range(cnt):
                walk(val + k, cur)

    walk(0, "")
    return g2p


def _iter_riff_list(buf: bytes, list_tag: bytes):
    p = buf.find(list_tag)
    while p >= 8 and buf[p - 8 : p - 4] != b"LIST":
        p = buf.find(list_tag, p + 4)
    if p < 8:
        return []
    end = p - 4 + struct.unpack_from("<I", buf, p - 4)[0]
    cur = p + 4
    if buf[cur : cur + 4] == b"LCNT":
        cur += 8 + struct.unpack_from("<I", buf, cur + 4)[0]
    out = []
    while cur + 12 <= end:
        if buf[cur : cur + 4] != b"LIST":
            csz = struct.unpack_from("<I", buf, cur + 4)[0]
            cur += 8 + csz + (csz & 1)
            continue
        esz = struct.unpack_from("<I", buf, cur + 4)[0]
        eend = cur + 8 + esz
        c2 = cur + 12
        subs = []
        while c2 + 8 <= eend:
            t2 = buf[c2 : c2 + 4].decode("ascii", "replace")
            s2 = struct.unpack_from("<I", buf, c2 + 4)[0]
            subs.append((t2, buf[c2 + 8 : c2 + 8 + s2]))
            c2 += 8 + s2 + (s2 & 1)
        out.append(subs)
        cur = eend + (esz & 1)
    return out


def _parse_wavs(proj: bytes) -> dict[bytes, int]:
    p = proj.find(b"WAVS")
    while p >= 8 and proj[p - 8 : p - 4] != b"LIST":
        p = proj.find(b"WAVS", p + 4)
    if p < 8:
        return {}
    end = p - 4 + struct.unpack_from("<I", proj, p - 4)[0]
    cur = p + 4
    wavs: dict[bytes, int] = {}
    while cur + 8 <= end:
        tag = proj[cur : cur + 4]
        csz = struct.unpack_from("<I", proj, cur + 4)[0]
        data = proj[cur + 8 : cur + 8 + csz]
        if tag == b"WAV " and len(data) >= 26:
            _bank_idx, sam_idx = struct.unpack_from("<II", data, 18)
            wavs[data[:16]] = sam_idx
        cur += 8 + csz + (csz & 1)
    return wavs


def extract_fsb5_oggs(bank_raw: bytes, serial_base: int) -> list[bytes]:
    off = bank_raw.find(b"FSB5")
    if off < 0:
        return []
    ver, nsam, shdr_sz, name_sz, data_sz, mode = struct.unpack_from("<6I", bank_raw, off + 4)
    if mode != 15:
        raise ValueError(f"Expected FSB5 Vorbis mode=15, got {mode}")
    hdr_sz = 60 if ver == 1 else 64
    shdr_off = off + hdr_sz
    data_base = shdr_off + shdr_sz + name_sz
    freqs = {1: 8000, 2: 11000, 3: 11025, 4: 16000, 5: 22050, 6: 24000, 7: 32000, 8: 44100, 9: 48000}
    cur = shdr_off
    samples = []
    for _ in range(nsam):
        meta = struct.unpack_from("<Q", bank_raw, cur)[0]
        cur += 8
        has_next = meta & 1
        freq = freqs.get((meta >> 1) & 0xF, 44100)
        ch = ((meta >> 5) & 1) + 1
        d_raw = (meta >> 7) & 0x7FFFFFF
        n_frames = (meta >> 34) & 0x3FFFFFFF
        crc = None
        while has_next:
            c = struct.unpack_from("<I", bank_raw, cur)[0]
            cur += 4
            has_next = c & 1
            csz = (c >> 1) & 0xFFFFFF
            ctype = (c >> 25) & 0x7F
            cdata = bank_raw[cur : cur + csz]
            cur += csz
            if ctype == 1:
                ch = cdata[0]
            elif ctype == 2:
                freq = struct.unpack_from("<I", cdata, 0)[0]
            elif ctype == 11:
                crc = struct.unpack_from("<I", cdata, 0)[0]
        samples.append((ch, freq, n_frames, d_raw, crc))
    max_raw = max((s[3] for s in samples), default=0)
    mult = 32 if max_raw * 32 < data_sz else 16
    comment = struct.pack("<B6sI", 3, b"vorbis", 12) + b"StreetRumble" + struct.pack("<IB", 0, 1)
    oggs: list[bytes] = []
    for idx, (ch, freq, n_frames, d_raw, crc) in enumerate(samples):
        if crc not in SETUP_HEADERS:
            raise ValueError(f"Unsupported FSB5 Vorbis CRC {crc:#x}")
        d_off = d_raw * mult
        d_end = samples[idx + 1][3] * mult if idx + 1 < nsam else data_sz
        payload = bank_raw[data_base + d_off : data_base + d_end]
        pkts = []
        p = 0
        plen = len(payload)
        while p + 2 <= plen:
            psz = struct.unpack_from("<H", payload, p)[0]
            p += 2
            if psz == 0 or p + psz > plen:
                break
            pkts.append(payload[p : p + psz])
            p += psz
        info = struct.pack("<B6sIBIiiiBB", 1, b"vorbis", 0, ch, freq, 0, 0, 0, (11 << 4) | 8, 1)
        setup = SETUP_HEADERS[crc]
        serial = (serial_base + idx) & 0xFFFFFFFF
        out = bytearray()
        out.extend(_ogg_page([info], 0, serial, 0, header_type=2))
        out.extend(_ogg_page([comment, setup], 0, serial, 1, header_type=0))
        seq = 2
        batch: list[bytes] = []
        batch_sz = 0
        total_pkts = len(pkts)
        for pi, pkt in enumerate(pkts):
            batch.append(pkt)
            batch_sz += len(pkt)
            last = pi == total_pkts - 1
            if last or len(batch) >= 16 or batch_sz >= 8192:
                out.extend(_ogg_page(batch, n_frames if last else -1, serial, seq, header_type=4 if last else 0))
                seq += 1
                batch.clear()
                batch_sz = 0
        oggs.append(bytes(out))
    return oggs


def extract_banks(streaming_assets: Path, out_dir: Path) -> dict[str, int]:
    out_dir.mkdir(parents=True, exist_ok=True)
    g2p = parse_stdt(streaming_assets / "Master.strings.bank")

    master_raw = (streaming_assets / "Master.bank").read_bytes()
    bus_parent: dict[bytes, bytes] = {}
    for subs in _iter_riff_list(master_raw, b"GBSS"):
        b = subs[0][1]
        if len(b) >= 34:
            bus_parent[b[:16]] = b[18:34]

    def bus_category(bus_guid: bytes, default_cat: int) -> int:
        seen = set()
        cur = bus_guid
        while cur and cur not in seen:
            seen.add(cur)
            p = g2p.get(cur, "")
            if p.startswith("bus:/BGM"):
                return 0
            if p.startswith("bus:/UI"):
                return 2
            if p.startswith("bus:/VFX") or p.startswith("bus:/SFX"):
                return 1
            cur = bus_parent.get(cur)
        return default_cat

    pak_path = out_dir / "fmod.pak"
    idx_path = out_dir / "fmod.idx"
    sample_records: list[tuple[int, int, int]] = []  # (offset, size, is_music)
    events: list[tuple[bytes, int, int, list[int], str]] = []  # (guid, bus, flags, sample_ids, path)

    pak_off = 0
    with pak_path.open("wb") as pak:
        for bank_idx, (bank_name, is_music) in enumerate((("BGM.bank", 1), ("VFX.bank", 0))):
            bank_path = streaming_assets / bank_name
            raw = bank_path.read_bytes()
            base_sample_id = len(sample_records)
            oggs = extract_fsb5_oggs(raw, 0x53520000 + bank_idx * 0x1000)
            for ogg in oggs:
                pad = (-pak_off) & 7
                if pad:
                    pak.write(b"\x00" * pad)
                    pak_off += pad
                pak.write(ogg)
                sample_records.append((pak_off, len(ogg), is_music))
                pak_off += len(ogg)

            ppos = raw.find(b"LIST")
            psz = struct.unpack_from("<I", raw, ppos + 4)[0]
            proj = raw[ppos : ppos + 8 + psz]
            wavs = _parse_wavs(proj)

            wais: dict[bytes, bytes] = {}
            for subs in _iter_riff_list(proj, b"WAIS"):
                waib = next(b for t, b in subs if t == "WAIB")
                wais[waib[:16]] = waib[16:32]

            muis: dict[bytes, list[bytes]] = {}
            for subs in _iter_riff_list(proj, b"MUIS"):
                muib = next(b for t, b in subs if t == "MUIB")
                plst = next((b for t, b in subs if t == "PLST"), b"")
                children = []
                for o in range(0, len(plst) - 15):
                    cand = plst[o : o + 16]
                    if cand in wais:
                        children.append(cand)
                muis[muib[:16]] = children

            evis: dict[bytes, bytes] = {}
            for subs in _iter_riff_list(proj, b"EVIS"):
                evib = next((b for t, b in subs if t == "EVIB"), b"")
                if len(evib) >= 32:
                    evis[evib[:16]] = evib[16:32]

            tlns: dict[bytes, tuple[list[bytes], bool]] = {}
            for subs in _iter_riff_list(proj, b"TLNS"):
                tlnb = next(b for t, b in subs if t == "TLNB")
                has_trns = any(t == "LIST" and b.startswith(b"TRNS") and len(b) > 4 for t, b in subs)
                refs = []
                for o in range(16, len(tlnb) - 15):
                    cand = tlnb[o : o + 16]
                    if cand in wais or cand in muis or cand in evis:
                        refs.append(cand)
                tlns[tlnb[:16]] = (refs, has_trns)

            pmls: dict[bytes, list[bytes]] = {}
            for subs in _iter_riff_list(proj, b"PMLS"):
                b0 = subs[0][1]
                refs = []
                for ti, (t, b) in enumerate(subs):
                    start = 16 if ti == 0 else 0
                    for o in range(start, len(b) - 15):
                        cand = b[o : o + 16]
                        if cand in wais or cand in muis or cand in evis:
                            refs.append(cand)
                pmls[b0[:16]] = refs

            ibss: dict[bytes, bytes] = {}
            for subs in _iter_riff_list(proj, b"IBSS"):
                ibsb = subs[0][1]
                if len(ibsb) >= 34:
                    ibss[ibsb[:16]] = ibsb[18:34]

            for subs in _iter_riff_list(proj, b"EVTS"):
                evtb = next(b for t, b in subs if t == "EVTB")
                eg = evtb[:16]
                epath = g2p.get(eg, "")
                is_snapshot = epath.startswith("snapshot:/")
                default_bus = 0 if is_music else (2 if "/ui" in epath.lower() else 1)
                bus_cat = default_bus
                loop = bool(is_music and "cleared" not in epath.lower() and "gameover" not in epath.lower())
                sids: list[int] = []
                for o in range(16, len(evtb) - 15):
                    cand = evtb[o : o + 16]
                    if cand in ibss:
                        bus_cat = bus_category(ibss[cand], default_bus)
                    if cand in tlns:
                        refs, has_trns = tlns[cand]
                        if has_trns and is_music:
                            loop = True
                        for r in refs:
                            if r in wais and wais[r] in wavs:
                                sids.append(base_sample_id + wavs[wais[r]])
                            elif r in muis:
                                for c in muis[r]:
                                    if c in wais and wais[c] in wavs:
                                        sids.append(base_sample_id + wavs[wais[c]])
                    if cand in pmls:
                        for r in pmls[cand]:
                            if r in wais and wais[r] in wavs:
                                sids.append(base_sample_id + wavs[wais[r]])
                            elif r in muis:
                                for c in muis[r]:
                                    if c in wais and wais[c] in wavs:
                                        sids.append(base_sample_id + wavs[wais[c]])
                sids = list(dict.fromkeys(sids))
                ev_refs: list[bytes] = []
                for o in range(16, len(evtb) - 15):
                    cand = evtb[o : o + 16]
                    if cand in tlns:
                        for r in tlns[cand][0]:
                            if r in evis:
                                ev_refs.append(evis[r])
                    if cand in pmls:
                        for r in pmls[cand]:
                            if r in evis:
                                ev_refs.append(evis[r])
                flags = (1 if loop else 0) | (2 if is_music else 0) | (4 if is_snapshot else 0)
                events.append([eg, bus_cat, flags, sids, epath, ev_refs])

    guid_to_sids = {e[0]: e[3] for e in events if e[3]}
    for e in events:
        if not e[3] and e[5]:
            for tgt in e[5]:
                for sid in guid_to_sids.get(tgt, ()):
                    if sid not in e[3]:
                        e[3].append(sid)
    events = [(e[0], e[1], e[2], e[3], e[4]) for e in events]

    # Write compact binary index SRF1:
    # Header: 4s magic="SRF1", u32 n_samples, u32 n_events, u32 reserved
    # Samples[n_samples]: u32 offset, u32 size, u32 flags (bit0=is_music)
    # Events[n_events]: 16s guid, u8 bus, u8 flags, u16 n_sids, u16 path_len, u16 pad, u16 sids[n_sids], bytes path + NUL padded to 4B
    buf = bytearray(struct.pack("<4sIII", b"SRF1", len(sample_records), len(events), 0))
    for off, sz, is_mus in sample_records:
        buf.extend(struct.pack("<III", off, sz, is_mus))
    for eg, bus_cat, flags, sids, epath in events:
        pb = epath.encode("utf-8")
        buf.extend(struct.pack("<16sBBHHH", eg, bus_cat, flags, len(sids), len(pb), 0))
        for sid in sids:
            buf.extend(struct.pack("<H", sid))
        buf.extend(pb + b"\x00")
        while len(buf) & 3:
            buf.append(0)
    idx_path.write_bytes(buf)
    return {
        "samples": len(sample_records),
        "events": len(events),
        "pak_bytes": pak_off,
        "idx_bytes": len(buf),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("streaming_assets", type=Path)
    ap.add_argument("out_dir", type=Path)
    args = ap.parse_args()
    info = extract_banks(args.streaming_assets, args.out_dir)
    print(f"fmod_extract: {info['samples']} samples, {info['events']} events, "
          f"pak={info['pak_bytes']/(1024*1024):.1f} MiB, idx={info['idx_bytes']} B", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
