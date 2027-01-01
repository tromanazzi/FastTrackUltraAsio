// SPDX-License-Identifier: GPL-3.0-only
// Fast Track Ultra ASIO driver (x64, libusbK). 8 in / 8 out, packed 24-bit.
#include <windows.h>
#include <mmsystem.h>
#include <avrt.h>
#include <libusbk.h>
#include "asiosys.h"
#include "asio.h"
#include "iasiodrv.h"
#include "panel.h"
#include "midi.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

static const CLSID kClsid = {0x6f1b2c4e,0x9d3a,0x4b7e,{0xa1,0x52,0x3c,0x8d,0x0e,0x47,0x9b,0x21}};
static HINSTANCE gModule;
static std::atomic<long> gObjects{0};
constexpr int kCh = 8, kFrame = 24, kPackets = 8;  // 1 ms per transfer

struct Transfer {
    std::vector<unsigned char> data;
    PKISO_CONTEXT iso = nullptr;
    KOVL_HANDLE ovl = nullptr;
    UINT length = 0;
};

class Driver : public IASIO {
    std::atomic<ULONG> refs{1};
    KUSB_HANDLE usb = nullptr;
    ULONG outMax = 0, inMax = 0;
    int rate = 48000;
    long size = 256;
    ASIOCallbacks* cb = nullptr;
    std::vector<unsigned char> buf[2][kCh][2];  // [isInput][channel][half]
    std::thread usbThread, hostThread, monitorThread;
    Settings cfg;
    MidiBridge& midi = midiBridge();
    HWND window = nullptr;
    std::atomic<bool> failed{false}, pending{false};
    std::atomic<int> emptyPk{0}, badPk{0}, late{0};
    std::atomic<bool> running{false};
    std::atomic<int> ready{0};
    std::atomic<unsigned long long> position{0}, stamp{0};
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    char error[124] = "";

    int minBuffer() const { return rate > 48000 ? 128 : 64; }
    bool openDevice() {
        KLST_HANDLE list = nullptr;
        KLST_DEVINFO_HANDLE info = nullptr;
        if (!LstK_Init(&list, KLST_FLAG_NONE)) return false;
        while (!usb && LstK_MoveNext(list, &info)) {
            if (info->Common.Vid != 0x0763 || info->Common.Pid != 0x2080) continue;
            if (!UsbK_Init(&usb, info)) { usb = nullptr; continue; }
            if (!UsbK_ClaimInterface(usb, 1, FALSE) || !UsbK_ClaimInterface(usb, 2, FALSE)) {
                UsbK_Free(usb);
                usb = nullptr;
            }
        }
        LstK_Free(list);
        return usb != nullptr;
    }
    ULONG openStream(UCHAR iface, UCHAR ep) {
        if (!UsbK_SelectInterface(usb, iface, FALSE) ||
            !UsbK_SetAltInterface(usb, iface, FALSE, 1)) return 0;
        WINUSB_PIPE_INFORMATION_EX pipe{};
        ULONG max = 0;
        for (UCHAR i = 0; UsbK_QueryPipeEx(usb, 1, i, &pipe); ++i)
            if (pipe.PipeId == ep) { max = pipe.MaximumBytesPerInterval; break; }
        unsigned char f[3] = {(unsigned char)rate, (unsigned char)(rate >> 8), (unsigned char)(rate >> 16)};
        WINUSB_SETUP_PACKET s{};
        s.RequestType = 0x22; s.Request = 0x01; s.Value = 0x0100; s.Index = ep; s.Length = 3;
        UINT done = 0;
        UCHAR on = 1;
        if (!UsbK_ControlTransfer(usb, s, f, 3, &done, nullptr) ||
            !UsbK_SetPipePolicy(usb, ep, ISO_ALWAYS_START_ASAP, 1, &on)) return 0;
        return max;
    }
    static HANDLE proAudio() {
        DWORD task = 0;
        HANDLE h = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
        if (h) AvSetMmThreadPriority(h, AVRT_PRIORITY_CRITICAL);
        return h;
    }
    bool submit(Transfer& t, bool input) {
        auto o = reinterpret_cast<LPOVERLAPPED>(t.ovl);
        BOOL ok = input ? UsbK_IsoReadPipe(usb, 0x81, t.data.data(), t.length, o, t.iso)
                        : UsbK_IsoWritePipe(usb, 0x01, t.data.data(), t.length, o, t.iso);
        return ok || GetLastError() == ERROR_IO_PENDING;
    }
    // USB thread: capture sets the pace; playback copies its packet sizes.
    void stream() {
        HANDLE mm = proAudio();
        KOVL_POOL_HANDLE pool = nullptr;
        const int depth = (int)cfg.depth;
        std::vector<Transfer> in(depth), out(depth);
        int badRun = 0;
        int rem = 0, half = 0;
        long pos = 0;
        bool ok = OvlK_Init(&pool, usb, depth * 2, KOVL_POOL_FLAG_NONE) != FALSE;
        for (int i = 0; ok && i < depth; ++i) {
            Transfer &r = in[i], &w = out[i];
            ok = IsoK_Init(&r.iso, kPackets, 0) && IsoK_Init(&w.iso, kPackets, 0) &&
                 OvlK_Acquire(&r.ovl, pool) && OvlK_Acquire(&w.ovl, pool);
            if (!ok) break;
            r.data.resize(kPackets * inMax);
            r.length = kPackets * inMax;
            w.data.assign(kPackets * outMax, 0);
            for (int p = 0; p < kPackets; ++p) {
                r.iso->IsoPackets[p].Offset = p * inMax;
                rem += rate;
                w.iso->IsoPackets[p].Offset = w.length;
                w.length += rem / 8000 * kFrame;
                rem %= 8000;
            }
        }
        for (int i = 0; ok && i < depth; ++i) ok = submit(in[i], true);
        for (int i = 0; ok && i < depth; ++i) ok = submit(out[i], false);

        for (int n = 0; ok && running; n = (n + 1) % depth) {
            Transfer &r = in[n], &w = out[n];
            UINT moved = 0;
            if (!OvlK_Wait(r.ovl, 1000, KOVL_WAIT_FLAG_NONE, &moved) ||
                !OvlK_Wait(w.ovl, 1000, KOVL_WAIT_FLAG_NONE, &moved)) break;
            w.length = 0;
            int good = 0;
            for (int p = 0; p < kPackets; ++p) {
                const auto& pk = r.iso->IsoPackets[p];
                int count = pk.Status == 0 ? pk.Length / kFrame : 0;
                const bool valid = count > 0;
                if (valid) ++good;
                else if (pk.Status) ++badPk;
                else ++emptyPk;
                if (!valid) { rem += rate; count = rem / 8000; rem %= 8000; }
                count = std::min(count, (int)(outMax / kFrame));
                w.iso->IsoPackets[p].Offset = w.length;
                for (int f = 0; f < count; ++f) {
                    unsigned char* dst = &w.data[w.length];
                    for (int c = 0; c < kCh; ++c) {
                        auto& i = buf[1][c][half];
                        auto& o = buf[0][c][half];
                        if (!i.empty()) {
                            if (valid) std::memcpy(&i[pos * 3], &r.data[pk.Offset + f * kFrame + c * 3], 3);
                            else std::memset(&i[pos * 3], 0, 3);
                        }
                        if (!o.empty()) std::memcpy(dst + c * 3, &o[pos * 3], 3);
                        else std::memset(dst + c * 3, 0, 3);
                    }
                    w.length += kFrame;
                    if (++pos == size) {  // half complete: hand it to the host
                        pos = 0;
                        position += size;
                        stamp = (unsigned long long)timeGetTime() * 1000000ull;
                        ready = half;
                        if (pending.exchange(true)) ++late;  // host still busy
                        SetEvent(event);
                        half ^= 1;
                    }
                }
            }
            OvlK_ReUse(w.ovl);
            OvlK_ReUse(r.ovl);
            ok = submit(w, false) && submit(r, true);
            badRun = good ? 0 : badRun + 1;
            if (badRun > 500) break;  // half a second without audio
        }
        if (running) failed = true;  // left the loop on an error
        UsbK_AbortPipe(usb, 0x01);
        UsbK_AbortPipe(usb, 0x81);
        for (int i = 0; i < depth; ++i)
            for (Transfer* t : {&in[i], &out[i]}) {
                if (t->ovl) OvlK_Release(t->ovl);
                if (t->iso) IsoK_Free(t->iso);
            }
        if (pool) OvlK_Free(pool);
        if (mm) AvRevertMmThreadCharacteristics(mm);
    }
    // Separate thread so the host's processing never delays USB submissions.
    void notify() {
        HANDLE mm = proAudio();
        while (running)
            if (WaitForSingleObject(event, 100) == WAIT_OBJECT_0 && running)
            {
                cb->bufferSwitch(ready, ASIOTrue);
                pending = false;
            }
        if (mm) AvRevertMmThreadCharacteristics(mm);
    }
    void requestReset() {
        if (cb) cb->asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
    }
    // Not real time: writes the log and reports a lost device to the host.
    void monitor() {
        char path[MAX_PATH + 32];
        GetTempPathA(MAX_PATH, path);
        std::strcat(path, "ftu_asio.log");
        FILE* f = cfg.log ? std::fopen(path, "a") : nullptr;
        if (f) std::fprintf(f, "start: %d Hz, buffer %d, queue %d ms\n", rate, (int)size, (int)cfg.depth);
        char seen[96] = "";
        for (int tick = 0; running; ++tick) {
            Sleep(100);
            if (f && tick % 50 == 49) { midi.counters(f); std::fflush(f); }  // every 5 s
            if (f && std::strcmp(seen, midi.status())) {  // log every change
                std::snprintf(seen, sizeof seen, "%s", midi.status());
                std::fprintf(f, "%s\n", seen);
                std::fflush(f);
            }
            if (f && tick % 10 == 9) {
                int e = emptyPk.exchange(0), b = badPk.exchange(0), l = late.exchange(0);
                if (e || b || l) {
                    std::fprintf(f, "t=%d s: empty %d, failed %d, late buffers %d\n", tick / 10, e, b, l);
                    std::fflush(f);
                }
            }
            if (failed) {
                if (f) std::fprintf(f, "stream lost, asking the host to reset\n");
                requestReset();
                break;
            }
        }
        if (f) std::fclose(f);
    }
    // Mixer unit 5 (as in Linux): control = output 1-8, channel = input 1-8.
    void applyMonitoring() {
        if (!cfg.monitor || !UsbK_ClaimInterface(usb, 0, FALSE)) return;
        for (int out = 0; out < 8; ++out)
            for (int in = 0; in < 8; ++in) {
                const bool on = cfg.monitor == 2 && out == in % 2;
                unsigned char v[2] = {0, static_cast<unsigned char>(on ? 0x00 : 0x80)};  // 0 dB or mute
                WINUSB_SETUP_PACKET p{};
                p.RequestType = 0x21; p.Request = 0x01; p.Length = 2;
                p.Value = static_cast<USHORT>(((out + 1) << 8) | (in + 1));
                p.Index = 5 << 8;
                UINT done = 0;
                UsbK_ControlTransfer(usb, p, v, 2, &done, nullptr);
            }
    }
    bool openStreams() {
        if (!usb && !openDevice()) return false;
        outMax = openStream(1, 0x01);
        inMax = openStream(2, 0x81);
        return outMax && inMax;
    }
    static void join(std::thread& t) {
        if (!t.joinable()) return;
        if (t.get_id() == std::this_thread::get_id()) t.detach();
        else t.join();
    }
    static void split(unsigned long long v, ASIOUInt32& hi, ASIOUInt32& lo) {
        hi = (ASIOUInt32)(v >> 32);
        lo = (ASIOUInt32)v;
    }

public:
    Driver() { ++gObjects; }
    ~Driver() {
        stop();
        if (usb) midi.stop(usb);
        if (usb) UsbK_Free(usb);
        CloseHandle(event);
        --gObjects;
    }
    STDMETHODIMP QueryInterface(REFIID id, void** p) override {
        if (id != IID_IUnknown && id != kClsid) { *p = nullptr; return E_NOINTERFACE; }
        *p = this;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG n = --refs;
        if (!n) delete this;
        return n;
    }
    ASIOBool init(void* sysHandle) override {
        window = static_cast<HWND>(sysHandle);
        cfg = loadSettings();
        if (usb || openDevice()) {
            midi.start(usb, gModule);  // ports live as long as the driver
            return ASIOTrue;
        }
        std::strcpy(error, "Fast Track Ultra not found or already in use");
        return ASIOFalse;
    }
    void getDriverName(char* n) override { std::strcpy(n, "FTU Open ASIO"); }
    ASIOInt32 getDriverVersion() override { return 1; }
    void getErrorMessage(char* s) override { std::strcpy(s, error); }
    ASIOError start() override {
        if (running) return ASE_OK;
        if (!cb) return ASE_NotPresent;
        if (failed || !openStreams()) {  // handle may be stale after a replug
            if (usb) midi.stop(usb);
            if (usb) UsbK_Free(usb);
            usb = nullptr;
            if (!openStreams()) return ASE_HWMalfunction;
        }
        midi.start(usb, gModule);  // no effect if already running
        applyMonitoring();
        failed = pending = false;
        emptyPk = badPk = late = 0;
        for (auto& dir : buf) for (auto& ch : dir) for (auto& h : ch) std::fill(h.begin(), h.end(), 0);
        position = 0;
        ResetEvent(event);
        running = true;
        hostThread = std::thread([this] { notify(); });
        usbThread = std::thread([this] { stream(); });
        monitorThread = std::thread([this] { monitor(); });
        return ASE_OK;
    }
    ASIOError stop() override {
        running = false;
        join(usbThread);
        join(hostThread);
        join(monitorThread);
        if (usb) {
            UsbK_SetAltInterface(usb, 1, FALSE, 0);
            UsbK_SetAltInterface(usb, 2, FALSE, 0);
        }
        return ASE_OK;
    }
    ASIOError getChannels(ASIOInt32* i, ASIOInt32* o) override { *i = *o = kCh; return ASE_OK; }
    ASIOError getLatencies(ASIOInt32* i, ASIOInt32* o) override {
        *i = (ASIOInt32)(size + rate / 1000);
        *o = (ASIOInt32)(size + rate * cfg.depth / 1000);
        return ASE_OK;
    }
    ASIOError getBufferSize(ASIOInt32* mn, ASIOInt32* mx, ASIOInt32* pref, ASIOInt32* gran) override {
        // USB delivers 1 ms at a time: a buffer must not be shorter than that.
        *mn = minBuffer(); *mx = 1024; *pref = 256; *gran = -1;
        return ASE_OK;
    }
    ASIOError canSampleRate(ASIOSampleRate r) override {
        return r == 44100 || r == 48000 || r == 88200 || r == 96000 ? ASE_OK : ASE_NoClock;
    }
    ASIOError getSampleRate(ASIOSampleRate* r) override { *r = rate; return ASE_OK; }
    ASIOError setSampleRate(ASIOSampleRate r) override {
        if (canSampleRate(r) != ASE_OK) return ASE_NoClock;
        rate = (int)r;  // applied at the next start()
        return ASE_OK;
    }
    ASIOError getClockSources(ASIOClockSource* c, ASIOInt32* n) override {
        *c = {};
        c->associatedChannel = c->associatedGroup = -1;
        c->isCurrentSource = ASIOTrue;
        std::strcpy(c->name, "Internal");
        *n = 1;
        return ASE_OK;
    }
    ASIOError setClockSource(ASIOInt32 i) override { return i == 0 ? ASE_OK : ASE_InvalidParameter; }
    ASIOError getSamplePosition(ASIOSamples* s, ASIOTimeStamp* t) override {
        split(position, s->hi, s->lo);
        split(stamp, t->hi, t->lo);
        return running ? ASE_OK : ASE_SPNotAdvancing;
    }
    ASIOError getChannelInfo(ASIOChannelInfo* c) override {
        if (c->channel < 0 || c->channel >= kCh) return ASE_InvalidParameter;
        c->isActive = buf[c->isInput ? 1 : 0][c->channel][0].empty() ? ASIOFalse : ASIOTrue;
        c->channelGroup = 0;
        c->type = ASIOSTInt24LSB;  // same layout as the USB stream
        std::snprintf(c->name, sizeof c->name, "%s %d", c->isInput ? "In" : "Out", (int)c->channel + 1);
        return ASE_OK;
    }
    ASIOError createBuffers(ASIOBufferInfo* info, ASIOInt32 n, ASIOInt32 frames, ASIOCallbacks* callbacks) override {
        if (frames < minBuffer() || frames > 1024 || (frames & (frames - 1))) return ASE_InvalidMode;
        disposeBuffers();
        size = frames;
        cb = callbacks;
        cfg = loadSettings();
        for (long k = 0; k < n; ++k) {
            auto& b = info[k];
            if (b.channelNum < 0 || b.channelNum >= kCh) { disposeBuffers(); return ASE_InvalidParameter; }
            for (int h = 0; h < 2; ++h) {
                auto& v = buf[b.isInput ? 1 : 0][b.channelNum][h];
                v.assign(frames * 3, 0);
                b.buffers[h] = v.data();
            }
        }
        return ASE_OK;
    }
    ASIOError disposeBuffers() override {
        stop();
        for (auto& dir : buf) for (auto& ch : dir) for (auto& h : ch) h.clear();
        cb = nullptr;
        return ASE_OK;
    }
    ASIOError controlPanel() override {
        Settings s = loadSettings();
        if (showPanel(gModule, window, s)) {
            saveSettings(s);
            requestReset();  // the host reopens the driver with the new values
        }
        return ASE_OK;
    }
    ASIOError future(ASIOInt32, void*) override { return ASE_InvalidParameter; }
    ASIOError outputReady() override { return ASE_NotPresent; }
};

struct Factory : IClassFactory {
    STDMETHODIMP QueryInterface(REFIID id, void** p) override {
        if (id != IID_IUnknown && id != IID_IClassFactory) { *p = nullptr; return E_NOINTERFACE; }
        *p = this;
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID id, void** p) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        Driver* d = new Driver();
        HRESULT hr = d->QueryInterface(id, p);
        d->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL) override { return S_OK; }
};
static Factory gFactory;

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) gModule = h;
    return TRUE;
}
STDAPI DllGetClassObject(REFCLSID cls, REFIID id, void** p) {
    return cls == kClsid ? gFactory.QueryInterface(id, p) : CLASS_E_CLASSNOTAVAILABLE;
}
STDAPI DllCanUnloadNow() { return gObjects ? S_FALSE : S_OK; }

#define CLSID_TEXT "{6F1B2C4E-9D3A-4B7E-A152-3C8D0E479B21}"
static const char* kClsidKey = "SOFTWARE\\Classes\\CLSID\\" CLSID_TEXT;
static const char* kAsioKey = "SOFTWARE\\ASIO\\FTU Open ASIO";

static bool setValue(const char* key, const char* name, const char* value) {
    return RegSetKeyValueA(HKEY_LOCAL_MACHINE, key, name, REG_SZ, value,
                           (DWORD)std::strlen(value) + 1) == ERROR_SUCCESS;
}
STDAPI DllRegisterServer() {
    char path[MAX_PATH];
    GetModuleFileNameA(gModule, path, MAX_PATH);
    char server[200];
    std::snprintf(server, sizeof server, "%s\\InprocServer32", kClsidKey);
    bool ok = setValue(server, nullptr, path) && setValue(server, "ThreadingModel", "Apartment") &&
              setValue(kAsioKey, "CLSID", CLSID_TEXT) && setValue(kAsioKey, "Description", "FTU Open ASIO");
    return ok ? S_OK : E_ACCESSDENIED;
}
STDAPI DllUnregisterServer() {
    RegDeleteTreeA(HKEY_LOCAL_MACHINE, kClsidKey);
    RegDeleteTreeA(HKEY_LOCAL_MACHINE, kAsioKey);
    return S_OK;
}
