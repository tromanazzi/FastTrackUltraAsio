// Full duplex test: inputs 1-2 are played on outputs 1-2 with a 250 ms echo.
// Playback packet sizes follow the capture packets (implicit feedback).
// Usage: ftu_duplex [rate] [queue depth in ms, 2..16]
#include <windows.h>
#include <libusbk.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
constexpr UCHAR kEpOut = 0x01, kEpIn = 0x81;
constexpr int kFrame = 24;    // 8 channels x 3 bytes
constexpr int kPackets = 8;   // 8 microframes = 1 ms per transfer
constexpr int kSeconds = 20;

int fail(const char* what) {
    std::printf("%s failed, Windows error %lu\n", what, GetLastError());
    return 1;
}

KUSB_HANDLE openDevice() {
    KLST_HANDLE list = nullptr;
    KLST_DEVINFO_HANDLE info = nullptr;
    KUSB_HANDLE usb = nullptr;
    if (!LstK_Init(&list, KLST_FLAG_NONE)) return nullptr;
    while (LstK_MoveNext(list, &info)) {
        if (info->Common.Vid != 0x0763 ||
            (info->Common.Pid != 0x2080 && info->Common.Pid != 0x2081)) continue;
        if (!UsbK_Init(&usb, info)) { usb = nullptr; continue; }
        if (UsbK_ClaimInterface(usb, 1, FALSE) && UsbK_ClaimInterface(usb, 2, FALSE)) break;
        UsbK_Free(usb);
        usb = nullptr;
    }
    LstK_Free(list);
    return usb;
}

// Activates alternate setting 1 and returns the endpoint's bytes per interval (0 = error).
ULONG openStream(KUSB_HANDLE usb, UCHAR iface, UCHAR ep, int rate) {
    if (!UsbK_SelectInterface(usb, iface, FALSE) ||
        !UsbK_SetAltInterface(usb, iface, FALSE, 1)) return 0;
    WINUSB_PIPE_INFORMATION_EX pipe{};
    ULONG size = 0;
    for (UCHAR i = 0; UsbK_QueryPipeEx(usb, 1, i, &pipe); ++i)
        if (pipe.PipeId == ep) { size = pipe.MaximumBytesPerInterval; break; }
    unsigned char freq[3] = { static_cast<unsigned char>(rate),
                              static_cast<unsigned char>(rate >> 8),
                              static_cast<unsigned char>(rate >> 16) };
    WINUSB_SETUP_PACKET setup{};
    setup.RequestType = 0x22;
    setup.Request = 0x01;   // SET_CUR sampling frequency
    setup.Value = 0x0100;
    setup.Index = ep;
    setup.Length = 3;
    UINT done = 0;
    UCHAR on = 1;
    if (!UsbK_ControlTransfer(usb, setup, freq, 3, &done, nullptr) ||
        !UsbK_SetPipePolicy(usb, ep, ISO_ALWAYS_START_ASAP, 1, &on)) return 0;
    return size;
}

struct Transfer {
    std::vector<unsigned char> data;
    PKISO_CONTEXT iso = nullptr;
    KOVL_HANDLE ovl = nullptr;
    UINT length = 0;
};

int peakOf(const unsigned char* p) {  // signed 24-bit little endian -> magnitude
    int v = p[0] | (p[1] << 8) | (p[2] << 16);
    if (v & 0x800000) v -= 0x1000000;
    return std::abs(v);
}
}  // namespace

int main(int argc, char** argv) {
    const int rate = argc > 1 ? std::atoi(argv[1]) : 48000;
    const int depth = argc > 2 ? std::atoi(argv[2]) : 4;
    if ((rate != 44100 && rate != 48000 && rate != 88200 && rate != 96000) ||
        depth < 2 || depth > 16) {
        std::puts("Usage: ftu_duplex [44100|48000|88200|96000] [2..16]");
        return 1;
    }
    KUSB_HANDLE usb = openDevice();
    if (!usb) { std::puts("Cannot claim interfaces 1 and 2"); return 1; }
    const ULONG outMax = openStream(usb, 1, kEpOut, rate);
    if (!outMax) return fail("Playback setup");
    const ULONG inMax = openStream(usb, 2, kEpIn, rate);
    if (!inMax) return fail("Capture setup");
    std::printf("Bytes per interval: out %lu, in %lu\nRunning for %d s...\n", outMax, inMax, kSeconds);

    KOVL_POOL_HANDLE pool = nullptr;
    if (!OvlK_Init(&pool, usb, depth * 2, KOVL_POOL_FLAG_NONE)) return fail("OvlK_Init");

    std::vector<Transfer> in(depth), out(depth);
    for (int i = 0; i < depth; ++i) {
        for (Transfer* t : { &in[i], &out[i] }) {
            if (!IsoK_Init(&t->iso, kPackets, 0) || !OvlK_Acquire(&t->ovl, pool))
                return fail("Allocation");
        }
        in[i].data.resize(kPackets * inMax);
        in[i].length = kPackets * inMax;
        for (int p = 0; p < kPackets; ++p) in[i].iso->IsoPackets[p].Offset = p * inMax;
        out[i].data.assign(kPackets * outMax, 0);
    }

    auto submitIn = [&](Transfer& t) {
        return UsbK_IsoReadPipe(usb, kEpIn, t.data.data(), t.length,
                                reinterpret_cast<LPOVERLAPPED>(t.ovl), t.iso) ||
               GetLastError() == ERROR_IO_PENDING;
    };
    auto submitOut = [&](Transfer& t) {
        return UsbK_IsoWritePipe(usb, kEpOut, t.data.data(), t.length,
                                 reinterpret_cast<LPOVERLAPPED>(t.ovl), t.iso) ||
               GetLastError() == ERROR_IO_PENDING;
    };

    // Echo delay line: stereo, 6 bytes per frame.
    std::vector<unsigned char> delay(static_cast<size_t>(rate / 4) * 6, 0);
    size_t pos = 0;

    // Prime playback with silence at the nominal rate.
    int remainder = 0;
    for (auto& t : out) {
        t.length = 0;
        for (int p = 0; p < kPackets; ++p) {
            remainder += rate;
            t.iso->IsoPackets[p].Offset = t.length;
            t.length += (remainder / 8000) * kFrame;
            remainder %= 8000;
        }
    }
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    for (auto& t : in) if (!submitIn(t)) return fail("First capture submit");
    for (auto& t : out) if (!submitOut(t)) return fail("First playback submit");

    long long frames = 0;
    int peak = 0, errors = 0, empty = 0, failed = 0;
    struct Stats { long long frames; int peak, errors, empty, failed; };
    std::vector<Stats> stats;
    stats.reserve(kSeconds);  // no allocation or printing while streaming
    for (int n = 0; n < kSeconds * 1000; ++n) {
        Transfer& r = in[n % depth];
        Transfer& w = out[n % depth];
        UINT moved = 0;
        if (!OvlK_Wait(r.ovl, 1000, KOVL_WAIT_FLAG_NONE, &moved)) return fail("Capture");
        if (!OvlK_Wait(w.ovl, 1000, KOVL_WAIT_FLAG_NONE, &moved)) return fail("Playback");
        errors += r.iso->ErrorCount + w.iso->ErrorCount;

        w.length = 0;
        for (int p = 0; p < kPackets; ++p) {
            const auto& packet = r.iso->IsoPackets[p];
            int count = packet.Status == 0 ? packet.Length / kFrame : 0;
            const bool valid = count > 0;
            if (packet.Status != 0) ++failed;
            else if (packet.Length == 0) ++empty;
            if (!valid) {  // nothing captured: send silence at the nominal rate
                remainder += rate;
                count = remainder / 8000;
                remainder %= 8000;
            }
            count = std::min(count, static_cast<int>(outMax / kFrame));
            w.iso->IsoPackets[p].Offset = w.length;
            for (int f = 0; f < count; ++f) {
                unsigned char* dst = &w.data[w.length];
                std::memset(dst, 0, kFrame);
                std::memcpy(dst, &delay[pos], 6);
                if (valid) {
                    const unsigned char* src = &r.data[packet.Offset + f * kFrame];
                    std::memcpy(&delay[pos], src, 6);
                    peak = std::max({ peak, peakOf(src), peakOf(src + 3) });
                } else {
                    std::memset(&delay[pos], 0, 6);
                }
                pos = (pos + 6) % delay.size();
                w.length += kFrame;
            }
            if (valid) frames += count;
        }

        OvlK_ReUse(w.ovl);
        if (!submitOut(w)) return fail("Playback submit");
        OvlK_ReUse(r.ovl);
        if (!submitIn(r)) return fail("Capture submit");

        if (n % 1000 == 999) {
            stats.push_back({ frames, peak, errors, empty, failed });
            frames = 0;
            peak = errors = empty = failed = 0;
        }
    }

    for (const Stats& x : stats)
        std::printf("frames %lld, peak %.1f dBFS, transfer errors %d, empty packets %d, failed packets %d\n",
                    x.frames, 20.0 * std::log10((x.peak + 1) / 8388608.0),
                    x.errors, x.empty, x.failed);

    UsbK_AbortPipe(usb, kEpOut);
    UsbK_AbortPipe(usb, kEpIn);
    UsbK_SetAltInterface(usb, 1, FALSE, 0);
    UsbK_SetAltInterface(usb, 2, FALSE, 0);
    for (auto* list : { &in, &out })
        for (auto& t : *list) { OvlK_Release(t.ovl); IsoK_Free(t.iso); }
    OvlK_Free(pool);
    UsbK_Free(usb);
    std::puts("Done.");
    return 0;
}
