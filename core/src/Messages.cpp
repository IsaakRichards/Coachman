// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "coachman/Messages.h"

#include "coachman/Protobuf.h"

namespace coachman {

int VideoConfig::width() const
{
    switch (resolution) {
    case kRes720p: return 1280;
    case kRes1080p: return 1920;
    default: return 800;
    }
}

int VideoConfig::height() const
{
    switch (resolution) {
    case kRes720p: return 720;
    case kRes1080p: return 1080;
    default: return 480;
    }
}

const ChannelInfo *ServiceDiscovery::videoChannel() const
{
    for (const auto &c : channels)
        if (c.isVideo())
            return &c;
    return nullptr;
}

const ChannelInfo *ServiceDiscovery::inputChannel() const
{
    for (const auto &c : channels)
        if (c.kind == ChannelInfo::Kind::Input)
            return &c;
    return nullptr;
}

int64_t readVarintField(const uint8_t *data, size_t size, uint32_t number, int64_t fallback)
{
    PbReader r(data, size);
    PbField f;
    while (r.next(f))
        if (f.number == number && f.type == WireType::Varint)
            return f.asInt();
    return fallback;
}

static void parseVideoConfig(const PbField &field, VideoConfig &vc)
{
    PbReader r(field.data, field.size);
    PbField f;
    while (r.next(f)) {
        switch (f.number) {
        case 1: vc.resolution = int(f.varint); break;
        case 2: vc.fps = int(f.varint); break;
        case 3: vc.marginWidth = uint32_t(f.varint); break;
        case 4: vc.marginHeight = uint32_t(f.varint); break;
        case 5: vc.dpi = uint32_t(f.varint); break;
        default: break;
        }
    }
}

static void parseAvChannel(const PbField &field, ChannelInfo &ch)
{
    PbReader r(field.data, field.size);
    PbField f;
    while (r.next(f)) {
        if (f.number == 1)
            ch.streamType = int(f.varint);
        else if (f.number == 2)
            ch.audioType = int(f.varint);
        else if (f.number == 4 && f.type == WireType::LengthDelimited) {
            VideoConfig vc;
            parseVideoConfig(f, vc);
            ch.videoConfigs.push_back(vc);
        }
    }
}

static void parseTouchConfig(const PbField &field, uint32_t &w, uint32_t &h)
{
    PbReader r(field.data, field.size);
    PbField f;
    while (r.next(f)) {
        if (f.number == 1)
            w = uint32_t(f.varint);
        else if (f.number == 2)
            h = uint32_t(f.varint);
    }
}

static void parseInputChannel(const PbField &field, ChannelInfo &ch)
{
    PbReader r(field.data, field.size);
    PbField f;
    while (r.next(f)) {
        if (f.number == 1) {
            if (f.type == WireType::Varint) {
                ch.keycodes.push_back(uint32_t(f.varint));
            } else if (f.type == WireType::LengthDelimited) { // packed repeated varints
                const uint8_t *p = f.data, *end = f.data + f.size;
                while (p < end) {
                    uint64_t v = 0;
                    int shift = 0;
                    while (p < end) {
                        const uint8_t b = *p++;
                        v |= uint64_t(b & 0x7f) << shift;
                        shift += 7;
                        if (!(b & 0x80))
                            break;
                    }
                    ch.keycodes.push_back(uint32_t(v));
                }
            }
        } else if (f.number == 2 && f.type == WireType::LengthDelimited) {
            parseTouchConfig(f, ch.touchWidth, ch.touchHeight);
        }
    }
}

static void parseChannel(const PbField &field, ChannelInfo &ch)
{
    PbReader r(field.data, field.size);
    PbField f;
    while (r.next(f)) {
        switch (f.number) {
        case 1: ch.id = uint32_t(f.varint); break;
        case 2: ch.kind = ChannelInfo::Kind::Sensor; break;
        case 3: ch.kind = ChannelInfo::Kind::AvOutput; parseAvChannel(f, ch); break;
        case 4: ch.kind = ChannelInfo::Kind::Input; parseInputChannel(f, ch); break;
        case 5: ch.kind = ChannelInfo::Kind::AvInput; break;
        case 6: ch.kind = ChannelInfo::Kind::Bluetooth; break;
        case 8: ch.kind = ChannelInfo::Kind::Navigation; break;
        case 12: ch.kind = ChannelInfo::Kind::Vendor; break;
        default: break;
        }
    }
}

bool parseServiceDiscovery(const uint8_t *data, size_t size, ServiceDiscovery &out)
{
    out = ServiceDiscovery();
    PbReader r(data, size);
    PbField f;
    while (r.next(f)) {
        switch (f.number) {
        case 1:
            if (f.type == WireType::LengthDelimited) {
                ChannelInfo ch;
                parseChannel(f, ch);
                out.channels.push_back(ch);
            }
            break;
        case 2: out.headUnitName = f.asString(); break;
        case 3: out.carModel = f.asString(); break;
        case 4: out.carYear = f.asString(); break;
        case 6: out.leftHandDrive = f.varint != 0; break;
        case 7: out.manufacturer = f.asString(); break;
        case 8: out.model = f.asString(); break;
        case 10: out.swVersion = f.asString(); break;
        default: break;
        }
    }
    return !r.error();
}

Bytes encodeServiceDiscovery(const ServiceDiscovery &sd)
{
    PbWriter w;
    for (const auto &ch : sd.channels) {
        PbWriter c;
        c.uint(1, ch.id);
        if (ch.kind == ChannelInfo::Kind::AvOutput) {
            PbWriter av;
            av.uint(1, uint64_t(ch.streamType));
            if (ch.audioType)
                av.uint(2, uint64_t(ch.audioType));
            for (const auto &vc : ch.videoConfigs) {
                PbWriter v;
                v.uint(1, uint64_t(vc.resolution)).uint(2, uint64_t(vc.fps))
                    .uint(3, vc.marginWidth).uint(4, vc.marginHeight).uint(5, vc.dpi);
                av.message(4, v);
            }
            c.message(3, av);
        } else if (ch.kind == ChannelInfo::Kind::Input) {
            PbWriter in;
            for (uint32_t k : ch.keycodes)
                in.uint(1, k);
            PbWriter touch;
            touch.uint(1, ch.touchWidth).uint(2, ch.touchHeight);
            in.message(2, touch);
            c.message(4, in);
        } else if (ch.kind == ChannelInfo::Kind::Sensor) {
            c.message(2, PbWriter());
        }
        w.message(1, c);
    }
    w.string(2, sd.headUnitName).string(3, sd.carModel).string(4, sd.carYear)
        .boolean(6, sd.leftHandDrive).string(7, sd.manufacturer).string(8, sd.model)
        .string(10, sd.swVersion);
    return w.data();
}

static void parseTouch(const PbField &field, TouchEvent &ev)
{
    PbReader r(field.data, field.size);
    PbField f;
    while (r.next(f)) {
        if (f.number == 1 && f.type == WireType::LengthDelimited) {
            TouchPoint pt;
            PbReader pr(f.data, f.size);
            PbField pf;
            while (pr.next(pf)) {
                if (pf.number == 1) pt.x = uint32_t(pf.varint);
                else if (pf.number == 2) pt.y = uint32_t(pf.varint);
                else if (pf.number == 3) pt.pointerId = uint32_t(pf.varint);
            }
            ev.points.push_back(pt);
        } else if (f.number == 2) {
            ev.actionIndex = uint32_t(f.varint);
        } else if (f.number == 3) {
            ev.action = TouchEvent::Action(f.varint);
        }
    }
}

bool parseInputEvent(const uint8_t *data, size_t size, TouchEvent &out, bool &hasTouch)
{
    out = TouchEvent();
    hasTouch = false;
    PbReader r(data, size);
    PbField f;
    while (r.next(f)) {
        if (f.number == 1)
            out.timestamp = f.varint;
        else if (f.number == 3 && f.type == WireType::LengthDelimited) {
            parseTouch(f, out);
            hasTouch = true;
        }
    }
    return !r.error();
}

Bytes encodeTouchInputEvent(const TouchEvent &ev)
{
    PbWriter touch;
    for (const auto &p : ev.points) {
        PbWriter loc;
        loc.uint(1, p.x).uint(2, p.y).uint(3, p.pointerId);
        touch.message(1, loc);
    }
    touch.uint(2, ev.actionIndex).uint(3, uint64_t(ev.action));
    PbWriter w;
    w.uint(1, ev.timestamp).message(3, touch);
    return w.data();
}

} // namespace coachman
