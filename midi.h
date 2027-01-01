// SPDX-License-Identifier: GPL-3.0-only
// Bridges USB MIDI (interface 3) to two virtual ports created by the driver:
// card DIN in -> "FTU MIDI In", "FTU MIDI Out" -> card DIN out.
#pragma once
#include <windows.h>
#include <libusbk.h>
#include <roapi.h>
#include <activation.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Midi2.h>
#include <winrt/Windows.Devices.Midi2.Enumeration.h>
#include <winrt/Windows.Devices.Midi2.Transports.Virtual.h>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Reaper's process has no registration for the MIDI SDK classes, so when Windows
// cannot activate one, ask the SDK DLL placed next to the driver directly.
inline HMODULE midiSdk = nullptr;
inline int32_t __stdcall activateMidiClass(void* classId, winrt::guid const& iid, void** factory) noexcept {
    const GUID& id = reinterpret_cast<const GUID&>(iid);
    const HSTRING name = static_cast<HSTRING>(classId);
    HRESULT hr = RoGetActivationFactory(name, id, factory);
    if (SUCCEEDED(hr) || !midiSdk) return hr;
    using Get = HRESULT(WINAPI*)(HSTRING, IActivationFactory**);
    auto get = reinterpret_cast<Get>(GetProcAddress(midiSdk, "DllGetActivationFactory"));
    IActivationFactory* f = nullptr;
    if (!get || FAILED(get(name, &f))) return hr;
    const HRESULT result = f->QueryInterface(id, factory);
    f->Release();
    return result;
}

class MidiBridge {
    using Connection = winrt::Windows::Devices::Midi2::MidiEndpointConnection;
    KUSB_HANDLE usb = nullptr;
    UCHAR epIn = 0, epOut = 0;
    std::atomic<bool> running{false};
    std::thread worker;  // reads USB while a card is attached
    std::mutex usbLock;  // guards writes against detach
    std::atomic<bool> ready{false}, creating{false};
    winrt::Windows::Devices::Midi2::MidiSession session{nullptr};
    Connection inPort{nullptr}, outPort{nullptr};
    std::vector<unsigned char> fromCard, fromPc;  // SysEx being assembled
    char text[96] = "MIDI: not started";
    std::atomic<int> cardEvents{0}, pcEvents{0};
    std::atomic<unsigned long> readError{0};

    static Connection createPort(winrt::Windows::Devices::Midi2::MidiSession const& session,
                                 const wchar_t* name, const wchar_t* id, bool toPc) {
        using namespace winrt::Windows::Devices::Midi2;
        using namespace winrt::Windows::Devices::Midi2::Enumeration;
        using namespace winrt::Windows::Devices::Midi2::Transports::Virtual;
        MidiDeclaredEndpointInfo info;
        info.Name(name);
        info.ProductInstanceId(id);
        info.SupportsMidi10Protocol(true);
        info.SupportsMidi20Protocol(false);
        info.SpecificationVersionMajor(1);
        info.SpecificationVersionMinor(1);
        info.HasStaticFunctionBlocks(true);
        MidiVirtualDeviceCreationConfig config(name, L"Fast Track Ultra", L"FTU", info);
        MidiFunctionBlock block;
        block.Number(0);
        block.IsActive(true);
        block.Name(name);
        block.FirstGroup(MidiGroup(static_cast<uint8_t>(0)));
        block.GroupCount(1);
        block.Direction(toPc ? MidiFunctionBlockDirection::BlockOutput : MidiFunctionBlockDirection::BlockInput);
        block.RepresentsMidi10Connection(MidiFunctionBlockRepresentsMidi10Connection::Not10);
        config.FunctionBlocks().Append(block);
        auto device = MidiVirtualDeviceManager::CreateVirtualDevice(config);
        if (!device) winrt::throw_hresult(E_FAIL);
        auto connection = session.CreateEndpointConnection(device.DeviceEndpointDeviceId());
        connection.AddMessageProcessingPlugin(device);
        return connection;
    }
    void writeUsb(unsigned char cin, unsigned char a, unsigned char b, unsigned char c) {
        std::lock_guard<std::mutex> lock(usbLock);
        if (!usb) return;
        unsigned char p[4] = {cin, a, b, c};
        UINT sent = 0;
        UsbK_WritePipe(usb, epOut, p, 4, &sent, nullptr);
    }
    // PC -> card. MIDI 1.0 data arrives as Universal MIDI Packets.
    void toCard(uint32_t w0, uint32_t w1) {
        const int type = w0 >> 28;
        const unsigned char s = (w0 >> 16) & 0xFF, d1 = (w0 >> 8) & 0x7F, d2 = w0 & 0x7F;
        if (type == 2) writeUsb(s >> 4, s, d1, d2);
        else if (type == 1) writeUsb(s >= 0xF8 ? 0x0F : s == 0xF2 ? 3 : s == 0xF1 || s == 0xF3 ? 2 : 5, s, d1, d2);
        else if (type == 3) {  // SysEx7: up to 6 data bytes per packet
            const int status = (w0 >> 20) & 0xF, n = (w0 >> 16) & 0xF;
            const unsigned char d[6] = {d1, d2, (unsigned char)(w1 >> 24), (unsigned char)(w1 >> 16),
                                        (unsigned char)(w1 >> 8), (unsigned char)w1};
            if (status <= 1) fromPc.assign(1, 0xF0);
            fromPc.insert(fromPc.end(), d, d + (n > 6 ? 6 : n));
            if (status != 0 && status != 3) return;
            fromPc.push_back(0xF7);
            for (size_t i = 0; i < fromPc.size(); i += 3) {
                const size_t left = fromPc.size() - i;
                writeUsb(left > 3 ? 4 : static_cast<unsigned char>(4 + left), fromPc[i],
                         left > 1 ? fromPc[i + 1] : 0, left > 2 ? fromPc[i + 2] : 0);
            }
        }
    }
    void sendSysex(Connection const& port) {
        using namespace winrt::Windows::Devices::Midi2;
        const size_t total = fromCard.size() >= 2 ? fromCard.size() - 2 : 0;  // without F0/F7
        size_t done = 0;
        do {
            const size_t n = total - done > 6 ? 6 : total - done;
            const uint32_t status = total <= 6 ? 0 : done == 0 ? 1 : done + n == total ? 3 : 2;
            unsigned char d[6] = {};
            for (size_t i = 0; i < n; ++i) d[i] = fromCard[1 + done + i];
            const uint32_t w0 = 0x30000000u | status << 20 | static_cast<uint32_t>(n) << 16 | d[0] << 8 | d[1];
            const uint32_t w1 = static_cast<uint32_t>(d[2]) << 24 | d[3] << 16 | d[4] << 8 | d[5];
            port.SendSingleMessagePacket(MidiMessage64(MidiClock::Now(), w0, w1));
            done += n;
        } while (done < total);
    }
    // Card -> PC: decode 4-byte USB-MIDI event packets.
    void fromUsb(const unsigned char* p, Connection const& port) {
        using namespace winrt::Windows::Devices::Midi2;
        const int cin = p[0] & 0x0F;
        const unsigned char s = p[1];
        if (cin < 2) return;
        ++cardEvents;
        if (cin == 4 || cin == 6 || cin == 7 || (cin == 5 && (s == 0xF7 || !fromCard.empty()))) {
            const int n = cin == 5 ? 1 : cin == 6 ? 2 : 3;
            if (s == 0xF0) fromCard.clear();
            fromCard.insert(fromCard.end(), p + 1, p + 1 + n);
            if (cin != 4) { sendSysex(port); fromCard.clear(); }
            else if (fromCard.size() > 65536) fromCard.clear();
            return;
        }
        const uint32_t type = s >= 0xF0 ? 1 : 2;
        const bool one = cin == 5 || cin == 15, two = cin == 2 || cin == 12 || cin == 13;
        const uint32_t w0 = type << 28 | s << 16 | (one ? 0 : p[2] << 8) | (one || two ? 0 : p[3]);
        port.SendSingleMessagePacket(MidiMessage32(MidiClock::Now(), w0));
    }
    // Creates the ports once. The thread never ends, so they last as long as the host.
    void createPorts(HINSTANCE module) {
        using namespace winrt::Windows::Devices::Midi2;
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(module, path, MAX_PATH);
        std::wstring dll(path);
        dll = dll.substr(0, dll.find_last_of(L'\\') + 1) + L"Windows.Devices.Midi2.dll";
        midiSdk = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        winrt_activation_handler = activateMidiClass;
        try {
            winrt::init_apartment();
            if (!MidiApi::EnsureServiceAvailable()) winrt::throw_hresult(E_FAIL);
            session = MidiSession::Create(L"FTU Open ASIO");
            inPort = createPort(session, L"FTU MIDI In", L"FTU-IN-0001", true);
            outPort = createPort(session, L"FTU MIDI Out", L"FTU-OUT-0001", false);
            outPort.MessageReceived([this](auto&&, MidiMessageReceivedEventArgs const& args) {
                ++pcEvents;
                auto packet = args.GetMessagePacket();
                auto two = packet.try_as<MidiMessage64>();
                toCard(packet.PeekFirstWord(), two ? two.Word1() : 0);
            });
            if (!inPort.Open() || !outPort.Open()) winrt::throw_hresult(E_FAIL);
            std::snprintf(text, sizeof text, "MIDI: ports created");
            ready = true;
            Sleep(INFINITE);
        } catch (winrt::hresult_error const& e) {
            std::snprintf(text, sizeof text, "MIDI: error 0x%08X", static_cast<unsigned>(e.code()));
        }
    }
    void readCard() {
        winrt::init_apartment();
        unsigned char data[512];
        while (running) {
            UINT got = 0;
            if (!UsbK_ReadPipe(usb, epIn, data, sizeof data, &got, nullptr)) {
                const DWORD e = GetLastError();
                if (e != ERROR_SEM_TIMEOUT) readError = e;  // a timeout just means silence
                Sleep(5);
                continue;
            }
            if (ready)
                for (UINT i = 0; i + 3 < got; i += 4) fromUsb(data + i, inPort);
        }
    }

public:
    // Attaches the card. The ports are created on the first call.
    void start(KUSB_HANDLE handle, HINSTANCE module) {
        if (running) return;
        {
            std::lock_guard<std::mutex> lock(usbLock);
            usb = handle;
        }
        epIn = epOut = 0;
        WINUSB_PIPE_INFORMATION_EX pipe{};
        if (UsbK_ClaimInterface(usb, 3, FALSE) && UsbK_SelectInterface(usb, 3, FALSE))
            for (UCHAR i = 0; UsbK_QueryPipeEx(usb, 0, i, &pipe); ++i)
                (pipe.PipeId & 0x80 ? epIn : epOut) = pipe.PipeId;
        if (!epIn || !epOut) { std::snprintf(text, sizeof text, "MIDI: interface 3 unavailable"); return; }
        ULONG timeout = 100;
        UsbK_SetPipePolicy(usb, epIn, PIPE_TRANSFER_TIMEOUT, sizeof timeout, &timeout);
        UsbK_SetPipePolicy(usb, epOut, PIPE_TRANSFER_TIMEOUT, sizeof timeout, &timeout);
        running = true;
        if (!creating.exchange(true)) {
            HMODULE pinned = nullptr;  // keep this DLL loaded while the ports exist
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                               reinterpret_cast<LPCWSTR>(module), &pinned);
            std::thread([this, module] { createPorts(module); }).detach();
        }
        worker = std::thread([this] { readCard(); });
    }
    // Detaches the card; the ports stay.
    void stop(KUSB_HANDLE handle) {
        if (handle != usb) return;
        running = false;
        if (worker.joinable()) worker.join();
        std::lock_guard<std::mutex> lock(usbLock);
        usb = nullptr;
    }
    const char* status() const { return text; }
    void counters(FILE* f) const {
        std::fprintf(f, "MIDI traffic: %d events from card, %d from PC, last USB read error %lu\n",
                     cardEvents.load(), pcEvents.load(), readError.load());
    }
};

// One per process, deliberately never destroyed.
inline MidiBridge& midiBridge() {
    static MidiBridge* bridge = new MidiBridge;
    return *bridge;
}
