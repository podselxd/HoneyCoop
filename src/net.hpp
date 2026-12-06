// Framed TCP transport for one host and one client. Socket I/O runs on its own thread;
// the game thread only touches the two locked queues.
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace net
{
    enum MsgType : uint8_t
    {
        MSG_HELLO = 1,
        MSG_GLOBALS = 2,          // host -> client: authoritative global values
        MSG_CLIENT_GLOBALS = 3,   // client -> host: globals the client player changed
        MSG_INSTANCES = 4,        // host -> client: full list of synced instances
        MSG_SAVE_FILE = 5,        // host -> client: save file bytes
        MSG_SYNC_STATE = 6,       // either way: sync on/off
        MSG_INST_REQUEST = 7,     // client -> host: send me everything about these instances
        MSG_INST_FULL = 8,        // host -> client: full variable dump of one instance
        MSG_INST_VARS = 9,        // host -> client: instance variables that changed
        MSG_CLIENT_CREATE = 10,   // client -> host: the client player built this
        MSG_CREATE_ACK = 11,      // host -> client: your instance is my instance #id
        MSG_DS_GLOBALS = 12,      // either way: contents of global ds_list/map/grid structures
        MSG_IN_GAME = 13,         // client -> host: 1 = a save is loaded and running, 0 = back in the menu
        MSG_CLIENT_INST_VARS = 14,// client -> host: instance variables the client player changed
        MSG_CURSOR = 15,          // either way: this player's mouse position in room coordinates
        MSG_INST_IDS = 16,        // host -> client: complete list of synced instance ids
        MSG_CULT = 17,            // either way: cult-creation screen presence + choices (both design the cult together)
        MSG_DS_DELTA = 18,        // either way: global ds structures as changes against the last one sent
        MSG_DS_RESYNC = 19,       // either way: my copy didn't match your delta, send this structure whole
    };

    struct Message
    {
        uint8_t type = 0;
        std::vector<uint8_t> data;
    };

    class Writer
    {
    public:
        std::vector<uint8_t> buf;
        void u8(uint8_t v) { buf.push_back(v); }
        void u32(uint32_t v) { raw(&v, 4); }
        void i32(int32_t v) { raw(&v, 4); }
        void f64(double v) { raw(&v, 8); }
        void str(const std::string& s)
        {
            u32((uint32_t)s.size());
            raw(s.data(), s.size());
        }
        void raw(const void* p, size_t n)
        {
            const uint8_t* b = static_cast<const uint8_t*>(p);
            buf.insert(buf.end(), b, b + n);
        }
    };

    class Reader
    {
    public:
        Reader(const std::vector<uint8_t>& d) : data(d) {}
        bool ok() const { return good; }
        bool done() const { return pos >= data.size(); }
        uint8_t u8() { uint8_t v = 0; raw(&v, 1); return v; }
        uint32_t u32() { uint32_t v = 0; raw(&v, 4); return v; }
        int32_t i32() { int32_t v = 0; raw(&v, 4); return v; }
        double f64() { double v = 0; raw(&v, 8); return v; }
        std::string str()
        {
            uint32_t n = u32();
            if (!good || pos + n > data.size()) { good = false; return {}; }
            std::string s(reinterpret_cast<const char*>(data.data() + pos), n);
            pos += n;
            return s;
        }
    private:
        void raw(void* p, size_t n)
        {
            if (!good || pos + n > data.size()) { good = false; memset(p, 0, n); return; }
            memcpy(p, data.data() + pos, n);
            pos += n;
        }
        const std::vector<uint8_t>& data;
        size_t pos = 0;
        bool good = true;
    };

    typedef void (*LogFn)(const char* fmt, ...);

    class Link
    {
    public:
        bool Start(bool isHost, const std::string& hostIp, uint16_t port, LogFn log)
        {
            m_isHost = isHost;
            m_hostIp = hostIp;
            m_port = port;
            m_log = log;
            InitializeCriticalSection(&m_lock);
            HANDLE t = CreateThread(nullptr, 0, &Link::ThreadMain, this, 0, nullptr);
            if (!t)
                return false;
            CloseHandle(t);
            return true;
        }

        bool Connected() const { return m_connected; }

        void Send(uint8_t type, const std::vector<uint8_t>& payload)
        {
            if (!m_connected)
                return;
            std::vector<uint8_t> frame(5 + payload.size());
            uint32_t len = (uint32_t)payload.size() + 1;
            memcpy(frame.data(), &len, 4);
            frame[4] = type;
            if (!payload.empty())
                memcpy(frame.data() + 5, payload.data(), payload.size());
            EnterCriticalSection(&m_lock);
            m_out.push_back(std::move(frame));
            LeaveCriticalSection(&m_lock);
        }

        bool Poll(Message& out)
        {
            EnterCriticalSection(&m_lock);
            bool has = !m_in.empty();
            if (has)
            {
                out = std::move(m_in.front());
                m_in.pop_front();
            }
            LeaveCriticalSection(&m_lock);
            return has;
        }

    private:
        static DWORD WINAPI ThreadMain(LPVOID self)
        {
            static_cast<Link*>(self)->Run();
            return 0;
        }

        void Run()
        {
            WSADATA wsa;
            if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
            {
                m_log("[net] WSAStartup failed\n");
                return;
            }
            for (;;)
            {
                SOCKET s = m_isHost ? AcceptOne() : ConnectOnce();
                if (s == INVALID_SOCKET)
                {
                    Sleep(2000);
                    continue;
                }
                u_long nb = 1;
                ioctlsocket(s, FIONBIO, &nb);
                int one = 1;
                setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
                EnterCriticalSection(&m_lock);
                m_out.clear();
                LeaveCriticalSection(&m_lock);
                m_connected = true;
                m_log("[net] connected\n");
                Pump(s);
                m_connected = false;
                closesocket(s);
                m_log("[net] disconnected\n");
                Message m;
                m.type = MSG_SYNC_STATE;
                m.data = { 0 };
                EnterCriticalSection(&m_lock);
                m_in.push_back(m);
                LeaveCriticalSection(&m_lock);
            }
        }

        SOCKET AcceptOne()
        {
            if (m_listen == INVALID_SOCKET)
            {
                m_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                int one = 1;
                // Exclusive: a second copy of the game must not silently share (and steal) the port.
                setsockopt(m_listen, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&one), sizeof(one));
                sockaddr_in a{};
                a.sin_family = AF_INET;
                a.sin_addr.s_addr = htonl(INADDR_ANY);
                a.sin_port = htons(m_port);
                if (bind(m_listen, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(m_listen, 1) != 0)
                {
                    m_log("[net] host: bind/listen on port %u failed (%d)\n", m_port, WSAGetLastError());
                    closesocket(m_listen);
                    m_listen = INVALID_SOCKET;
                    return INVALID_SOCKET;
                }
                m_log("[net] host: listening on port %u\n", m_port);
            }
            return accept(m_listen, nullptr, nullptr);
        }

        SOCKET ConnectOnce()
        {
            addrinfo hints{}, *res = nullptr;
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            char port[16];
            wsprintfA(port, "%u", m_port);
            if (getaddrinfo(m_hostIp.c_str(), port, &hints, &res) != 0 || !res)
            {
                if (m_failures++ % 15 == 0)
                    m_log("[net] bad host address '%s\n", m_hostIp.c_str());
                return INVALID_SOCKET;
            }
            SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
            if (connect(s, res->ai_addr, (int)res->ai_addrlen) != 0)
            {
                // Say why, now and then: 10060 = no answer (VPN/firewall), 10061 = refused (host game not open).
                int err = WSAGetLastError();
                if (m_failures++ % 15 == 0)
                    m_log("[net] can't reach host %s:%u (error %d)\n", m_hostIp.c_str(), m_port, err);
                closesocket(s);
                s = INVALID_SOCKET;
            }
            freeaddrinfo(res);
            return s;
        }

        void Pump(SOCKET s)
        {
            std::vector<uint8_t> inbuf;
            std::vector<uint8_t> pending;
            size_t pendingOff = 0;
            char tmp[65536];
            for (;;)
            {
                if (pendingOff >= pending.size())
                {
                    pending.clear();
                    pendingOff = 0;
                    EnterCriticalSection(&m_lock);
                    while (!m_out.empty() && pending.size() < (1u << 20))
                    {
                        auto& f = m_out.front();
                        pending.insert(pending.end(), f.begin(), f.end());
                        m_out.pop_front();
                    }
                    LeaveCriticalSection(&m_lock);
                }

                fd_set rd, wr;
                FD_ZERO(&rd);
                FD_ZERO(&wr);
                FD_SET(s, &rd);
                if (pendingOff < pending.size())
                    FD_SET(s, &wr);
                timeval tv{ 0, 10000 };
                if (select(0, &rd, &wr, nullptr, &tv) == SOCKET_ERROR)
                    return;

                if (FD_ISSET(s, &wr))
                {
                    int n = send(s, reinterpret_cast<const char*>(pending.data() + pendingOff),
                        (int)(pending.size() - pendingOff), 0);
                    if (n == SOCKET_ERROR)
                    {
                        if (WSAGetLastError() != WSAEWOULDBLOCK)
                            return;
                    }
                    else
                        pendingOff += n;
                }

                if (FD_ISSET(s, &rd))
                {
                    int n = recv(s, tmp, sizeof(tmp), 0);
                    if (n == 0)
                        return;
                    if (n == SOCKET_ERROR)
                    {
                        if (WSAGetLastError() != WSAEWOULDBLOCK)
                            return;
                    }
                    else
                    {
                        inbuf.insert(inbuf.end(), tmp, tmp + n);
                        size_t off = 0;
                        while (inbuf.size() - off >= 4)
                        {
                            uint32_t len;
                            memcpy(&len, inbuf.data() + off, 4);
                            if (len == 0 || len > (64u << 20))
                                return;
                            if (inbuf.size() - off - 4 < len)
                                break;
                            Message m;
                            m.type = inbuf[off + 4];
                            m.data.assign(inbuf.begin() + off + 5, inbuf.begin() + off + 4 + len);
                            EnterCriticalSection(&m_lock);
                            m_in.push_back(std::move(m));
                            LeaveCriticalSection(&m_lock);
                            off += 4 + len;
                        }
                        inbuf.erase(inbuf.begin(), inbuf.begin() + off);
                    }
                }
            }
        }

        bool m_isHost = true;
        std::string m_hostIp;
        uint16_t m_port = 0;
        LogFn m_log = nullptr;
        SOCKET m_listen = INVALID_SOCKET;
        unsigned m_failures = 0;
        volatile bool m_connected = false;
        CRITICAL_SECTION m_lock;
        std::deque<std::vector<uint8_t>> m_out;
        std::deque<Message> m_in;
    };
}
