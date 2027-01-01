// Fast Track Ultra feasibility test: sine wave on outputs 1-2 via libusbK.
// Usage: ftu_sine [44100|48000|88200|96000] [--probe]
#include <windows.h>
#include <libusbk.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
constexpr UCHAR kInterface = 1, kAlt = 1, kEpOut = 0x01;
constexpr int kChannels = 8, kBytesPerSample = 3;
constexpr int kFrameBytes = kChannels * kBytesPerSample;  // 24
constexpr int kPackets = 32;    // microframes per transfer = 4 ms
constexpr int kTransfers = 4;   // 16 ms queued: safe, not yet low latency

int fail(const char* what) {
    std::printf("%s failed, Windows error %lu\n", what, GetLastError());
    return 1;
}

// Opens the first 0763:2080/2081 function that owns interface 1.
KUSB_HANDLE openDevice() {
    KLST_HANDLE list = nullptr;
    KLST_DEVINFO_HANDLE info = nullptr;
    KUSB_HANDLE usb = nullptr;
    if (!LstK_Init(&list, KLST_FLAG_NONE)) return nullptr;
    while (LstK_MoveNext(list, &info)) {
        if (info->Common.Vid != 0x0763 ||
            (info->Common.Pid != 0x2080 && info->Common.Pid != 0x2081)) continue;
        if (!UsbK_Init(&usb, info)) { usb = nullptr; continue; }
        if (UsbK_ClaimInterface(usb, kInterface, FALSE)) break;
        UsbK_Free(usb);
        usb = nullptr;
    }
    LstK_Free(list);
    return usb;
}

struct Transfer {
    std::vector<unsigned char> data;
    PKISO_CONTEXT iso = nullptr;
    KOVL_HANDLE ovl = nullptr;
    UINT length = 0;
};

// Fills one transfer. Packet length = next offset - this offset.
void fill(Transfer& t, int rate, int& remainder, double& phase) {
    const double step = 2.0 * 3.14159265358979323846 * 440.0 / rate;
    UINT offset = 0;
    for (int p = 0; p < kPackets; ++p) {
        remainder += rate;
        const int frames = remainder / 8000;  // e.g. 6 at 48 kHz, 5 or 6 at 44.1
        remainder %= 8000;
        t.iso->IsoPackets[p].Offset = offset;
        for (int f = 0; f < frames; ++f) {
            const int s = static_cast<int>(std::sin(phase) * 0.05 * 8388607);  // about -26 dBFS
            phase = std::fmod(phase + step, 2.0 * 3.14159265358979323846);
            unsigned char* out = &t.data[offset];
            std::memset(out, 0, kFrameBytes);
            for (int ch = 0; ch < 2; ++ch) {
                out[ch * 3 + 0] = s & 0xFF;
                out[ch * 3 + 1] = (s >> 8) & 0xFF;
                out[ch * 3 + 2] = (s >> 16) & 0xFF;
            }
            offset += kFrameBytes;
        }
    }
    t.length = offset;
}
}  // namespace

int main(int argc, char** argv) {
    int rate = 48000;
    bool probeOnly = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--probe")) probeOnly = true;
        else rate = std::atoi(argv[i]);
    }
    if (rate != 44100 && rate != 48000 && rate != 88200 && rate != 96000) {
        std::puts("Unsupported sample rate");
        return 1;
    }

    KUSB_HANDLE usb = openDevice();
    if (!usb) { std::puts("Device not found. Is interface 1 bound to libusbK?"); return 1; }
    if (!UsbK_SetAltInterface(usb, kInterface, FALSE, kAlt)) return fail("SetAltInterface");

    WINUSB_PIPE_INFORMATION_EX pipe{};
    bool found = false;
    for (UCHAR i = 0; UsbK_QueryPipeEx(usb, kAlt, i, &pipe); ++i)
        if (pipe.PipeId == kEpOut) { found = true; break; }
    if (!found) return fail("Finding endpoint 0x01");
    std::printf("EP 0x01: max packet %u, max bytes/interval %lu, bInterval %u\n",
                pipe.MaximumPacketSize, pipe.MaximumBytesPerInterval, pipe.Interval);
    if (probeOnly) { UsbK_Free(usb); return 0; }
    if (pipe.Interval != 1) { std::puts("Expected one packet per microframe"); return 1; }
    if (static_cast<ULONG>((rate + 7999) / 8000 * kFrameBytes) > pipe.MaximumBytesPerInterval) {
        std::puts("Rate does not fit in the endpoint");
        return 1;
    }

    // UAC1-style SET_CUR of the sampling frequency on the endpoint (as Linux does).
    unsigned char freq[3] = { static_cast<unsigned char>(rate),
                              static_cast<unsigned char>(rate >> 8),
                              static_cast<unsigned char>(rate >> 16) };
    WINUSB_SETUP_PACKET setup{};
    setup.RequestType = 0x22;  // host-to-device, class, endpoint
    setup.Request = 0x01;      // SET_CUR
    setup.Value = 0x0100;      // sampling frequency control
    setup.Index = kEpOut;
    setup.Length = 3;
    UINT done = 0;
    if (!UsbK_ControlTransfer(usb, setup, freq, 3, &done, nullptr)) return fail("Set sample rate");

    UCHAR on = 1;
    if (!UsbK_SetPipePolicy(usb, kEpOut, ISO_ALWAYS_START_ASAP, 1, &on)) return fail("SetPipePolicy");
    KOVL_POOL_HANDLE pool = nullptr;
    if (!OvlK_Init(&pool, usb, kTransfers, KOVL_POOL_FLAG_NONE)) return fail("OvlK_Init");

    int remainder = 0;
    double phase = 0;
    Transfer transfers[kTransfers];
    auto submit = [&](Transfer& t) {
        fill(t, rate, remainder, phase);
        if (UsbK_IsoWritePipe(usb, kEpOut, t.data.data(), t.length,
                              reinterpret_cast<LPOVERLAPPED>(t.ovl), t.iso)) return true;
        return GetLastError() == ERROR_IO_PENDING;
    };

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    for (auto& t : transfers) {
        t.data.resize(kPackets * (rate / 8000 + 1) * kFrameBytes);
        if (!IsoK_Init(&t.iso, kPackets, 0) || !OvlK_Acquire(&t.ovl, pool)) return fail("Allocation");
    }
    for (auto& t : transfers)
        if (!submit(t)) return fail("First submit");

    std::printf("Playing 440 Hz at %d Hz for 5 seconds...\n", rate);
    for (int n = 0; n < 1250; ++n) {  // 1250 x 4 ms
        Transfer& t = transfers[n % kTransfers];
        UINT sent = 0;
        if (!OvlK_Wait(t.ovl, 1000, KOVL_WAIT_FLAG_NONE, &sent)) return fail("Transfer");
        if (t.iso->ErrorCount) std::printf("%d packet errors\n", t.iso->ErrorCount);
        OvlK_ReUse(t.ovl);
        if (!submit(t)) return fail("Submit");
    }

    UsbK_AbortPipe(usb, kEpOut);
    UsbK_SetAltInterface(usb, kInterface, FALSE, 0);
    for (auto& t : transfers) { OvlK_Release(t.ovl); IsoK_Free(t.iso); }
    OvlK_Free(pool);
    UsbK_Free(usb);
    std::puts("Done.");
    return 0;
}