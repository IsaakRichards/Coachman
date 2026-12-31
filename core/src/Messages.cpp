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

const ChannelInfo *ServiceDiscovery::microphoneChannel() const
{
    for (const auto &c : channels)
        if (c.kind == ChannelInfo::Kind::AvInput && c.streamType == kStreamAudio)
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

const ChannelInfo *ServiceDiscovery::audioChannel(int type) const
{
    // The codec may be left out: uncompressed is the default.
    for (const auto &c : channels)
        if (c.kind == ChannelInfo::Kind::AvOutput && c.audioType == type && c.streamType <= kStreamAudio)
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

static void parseAudioConfig(const PbField &field, AudioConfig &ac)
{
    PbReader r(field.data, field.size);
    PbField f;
    while (r.next(f)) {
        switch (f.number) {
        case 1: ac.sampleRate = uint32_t(f.varint); break;
        case 2: ac.bits = uint32_t(f.varint); break;
        case 3: ac.channels = uint32_t(f.varint); break;
        default: break;
        }
    }
}

static void parseMicrophone(const PbField &field, ChannelInfo &ch)
{
    ch.streamType = kStreamAudio; // unless it says otherwise
    PbReader r(field.data, field.size);
    PbField f;
    while (r.next(f)) {
        if (f.number == 1 && f.type == WireType::Varint) {
            ch.streamType = int(f.varint);
        } else if (f.number == 2 && f.type == WireType::LengthDelimited) {
            AudioConfig ac{16000, 16, 1};
            parseAudioConfig(f, ac);
            ch.audioConfigs.push_back(ac);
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
        else if (f.number == 3 && f.type == WireType::LengthDelimited) {
            AudioConfig ac;
            parseAudioConfig(f, ac);
            ch.audioConfigs.push_back(ac);
        }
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

// Varints in a field that may be packed (one length-delimited run) or repeated one by one.
static void readVarints(const PbField &f, std::vector<int> &out)
{
    if (f.type == WireType::Varint) {
        out.push_back(int(int64_t(f.varint)));
        return;
    }
    if (f.type != WireType::LengthDelimited)
        return;
    const uint8_t *p = f.data, *end = f.data + f.size;
    while (p < end) {
        uint64_t v = 0;
        int shift = 0;
        while (p < end && shift < 64) {
            const uint8_t b = *p++;
            v |= uint64_t(b & 0x7f) << shift;
            shift += 7;
            if (!(b & 0x80))
                break;
        }
        out.push_back(int(int64_t(v))); // -1 ("unavailable") comes as a 64-bit varint
    }
}

// SensorSourceService: 1 repeated Sensor {1: type}.
static void parseSensorService(const PbField &field, ChannelInfo &ch)
{
    PbReader r(field.data, field.size);
    PbField f;
    while (r.next(f)) {
        if (f.number == 1 && f.type == WireType::LengthDelimited) {
            const int64_t type = readVarintField(f.data, f.size, 1, 0);
            if (type > 0)
                ch.sensorTypes.push_back(int(type));
        }
    }
}

// BluetoothService: 1 car address, 2 packed pairing methods.
static void parseBluetoothService(const PbField &field, ChannelInfo &ch)
{
    PbReader r(field.data, field.size);
    PbField f;
    while (r.next(f)) {
        if (f.number == 1 && f.type == WireType::LengthDelimited)
            ch.carBluetoothAddress = f.asString();
        else if (f.number == 2)
            readVarints(f, ch.pairingMethods);
    }
}

static void parseChannel(const PbField &field, ChannelInfo &ch)
{
    PbReader r(field.data, field.size);
    PbField f;
    while (r.next(f)) {
        if (f.number >= 2 && ch.serviceField == 0)
            ch.serviceField = int(f.number);
        switch (f.number) {
        case 1: ch.id = uint32_t(f.varint); break;
        case 2: ch.kind = ChannelInfo::Kind::Sensor; parseSensorService(f, ch); break;
        case 3: ch.kind = ChannelInfo::Kind::AvOutput; parseAvChannel(f, ch); break;
        case 4: ch.kind = ChannelInfo::Kind::Input; parseInputChannel(f, ch); break;
        case 5: ch.kind = ChannelInfo::Kind::AvInput; parseMicrophone(f, ch); break;
        case 6: ch.kind = ChannelInfo::Kind::Bluetooth; parseBluetoothService(f, ch); break;
        case 8: ch.kind = ChannelInfo::Kind::Navigation; break;
        case 12: ch.kind = ChannelInfo::Kind::Vendor; break;
        default: break;
        }
    }
}

std::string ChannelInfo::describe() const
{
    auto list = [](const std::vector<int> &v) {
        std::string s;
        for (int x : v)
            s += (s.empty() ? "" : " ") + std::to_string(x);
        return s;
    };
    switch (serviceField) {
    case 2: return "sensors (" + list(sensorTypes) + ")";
    case 3:
        if (isVideo()) {
            std::string s = "video";
            for (const VideoConfig &v : videoConfigs)
                s += " " + std::to_string(v.width()) + "x" + std::to_string(v.height()) + "@" + std::to_string(v.framesPerSecond());
            return s;
        }
        return "sound, type " + std::to_string(audioType);
    case 4: return "input, " + std::to_string(keycodes.size()) + " keys, touch " + std::to_string(touchWidth) + "x"
                   + std::to_string(touchHeight);
    case 5: return "microphone";
    case 6: return "bluetooth " + carBluetoothAddress + " (pairing " + list(pairingMethods) + ")";
    case 7: return "radio";
    case 8: return "navigation status";
    case 9: return "media playback status";
    case 10: return "phone status";
    case 11: return "media browser";
    case 12: return "vendor extension";
    case 13: return "notifications";
    case 14: return "wifi projection";
    default: return "service " + std::to_string(serviceField);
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
            for (const auto &ac : ch.audioConfigs) {
                PbWriter a;
                a.uint(1, ac.sampleRate).uint(2, ac.bits).uint(3, ac.channels);
                av.message(3, a);
            }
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
        } else if (ch.kind == ChannelInfo::Kind::AvInput) {
            PbWriter mic;
            mic.uint(1, uint64_t(ch.streamType));
            for (const auto &ac : ch.audioConfigs) {
                PbWriter a;
                a.uint(1, ac.sampleRate).uint(2, ac.bits).uint(3, ac.channels);
                mic.message(2, a);
            }
            c.message(5, mic);
        } else if (ch.kind == ChannelInfo::Kind::Sensor) {
            PbWriter sensors;
            for (int t : ch.sensorTypes) {
                PbWriter one;
                one.uint(1, uint64_t(t));
                sensors.message(1, one);
            }
            c.message(2, sensors);
        } else if (ch.kind == ChannelInfo::Kind::Bluetooth) {
            PbWriter bt;
            bt.string(1, ch.carBluetoothAddress);
            for (int m : ch.pairingMethods)
                bt.int64(2, m);
            c.message(6, bt);
        } else if (ch.serviceField > 6) {
            c.message(uint32_t(ch.serviceField), PbWriter()); // navigation status, phone status, ...: empty is enough here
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

std::vector<KeyEvent> parseKeyEvents(const uint8_t *data, size_t size)
{
    std::vector<KeyEvent> out;
    PbReader r(data, size);
    PbField f;
    while (r.next(f)) {
        if (f.number != 4 || f.type != WireType::LengthDelimited)
            continue;
        PbReader list(f.data, f.size);
        PbField k;
        while (list.next(k)) {
            if (k.number != 1 || k.type != WireType::LengthDelimited)
                continue;
            KeyEvent ev;
            PbReader kr(k.data, k.size);
            PbField v;
            while (kr.next(v)) {
                if (v.number == 1)
                    ev.code = uint32_t(v.varint);
                else if (v.number == 2)
                    ev.down = v.varint != 0;
            }
            out.push_back(ev);
        }
    }
    return out;
}

Bytes encodeKeyInputEvent(const KeyEvent &ev)
{
    PbWriter key, keys, w;
    key.uint(1, ev.code).boolean(2, ev.down);
    keys.message(1, key);
    w.uint(1, 1).message(4, keys);
    return w.data();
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
