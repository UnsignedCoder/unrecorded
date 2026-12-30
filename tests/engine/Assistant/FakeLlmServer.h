#pragma once
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace unsignedhx::TestSupport {
#if defined(_WIN32)
    namespace FakeSock {
        /** Winsock socket handle. */
        using Handle = SOCKET;
        /** Length type of getsockname. */
        using Length = int;
        /** Flags for send(). */
        constexpr int SendFlags = 0;
        /** @brief Starts Winsock. */
        inline void Startup() {
            WSADATA Data{};
            WSAStartup(MAKEWORD(2, 2), &Data);
        }
        /** @brief Stops Winsock. */
        inline void Cleanup() { WSACleanup(); }
        /** @brief The last socket error. */
        inline int LastError() { return WSAGetLastError(); }
        /** @brief Closes a socket. */
        inline void Close(Handle S) { closesocket(S); }
        /** @brief Wakes a thread blocked in accept() on Listener (closing it does, on Windows). */
        inline void WakeAccept(Handle) {}
        /** @brief select()'s first argument (ignored by Winsock). */
        inline int SelectWidth(Handle) { return 0; }
        /** Both directions, for shutdown(). */
        constexpr int Both = SD_BOTH;
        /** Sending direction, for shutdown(). */
        constexpr int Send = SD_SEND;
    } // namespace FakeSock
#else
    namespace FakeSock {
        /** POSIX socket descriptor. */
        using Handle = int;
        /** Length type of getsockname. */
        using Length = socklen_t;
        /** Flags for send(): no SIGPIPE when the client already left. */
        constexpr int SendFlags = MSG_NOSIGNAL;
        /** @brief Nothing to start on POSIX. */
        inline void Startup() {}
        /** @brief Nothing to stop on POSIX. */
        inline void Cleanup() {}
        /** @brief The last socket error. */
        inline int LastError() { return errno; }
        /** @brief Closes a socket. */
        inline void Close(Handle S) { ::close(S); }
        /** @brief Wakes a thread blocked in accept() on Listener: on Linux closing it doesn't, shutdown does. */
        inline void WakeAccept(Handle Listener) { ::shutdown(Listener, SHUT_RDWR); }
        /** @brief select()'s first argument. */
        inline int SelectWidth(Handle S) { return S + 1; }
        /** Both directions, for shutdown(). */
        constexpr int Both = SHUT_RDWR;
        /** Sending direction, for shutdown(). */
        constexpr int Send = SHUT_WR;
    } // namespace FakeSock
#ifndef INVALID_SOCKET
#define INVALID_SOCKET (-1)
#endif
#ifndef SOCKET_ERROR
#define SOCKET_ERROR (-1)
#endif
#endif
    /**
     * @brief A tiny HTTP/1.1 server on 127.0.0.1 that replays scripted responses: the "local fake
     *        provider" the assistant tests talk to (no real API key, no network).
     *
     * Each accepted connection reads one request (headers + Content-Length body), records it, and
     * answers with the next scripted response: status, headers, then the body in the given chunks
     * (with an optional pause between them, so SSE really streams). Connection: close.
     *
     * A socket that can't be bound or listened on leaves IsListening() false, prints why to
     * stderr and points Url() at port 0, so the test fails at once instead of timing out (the
     * header is shared by GoogleTest and Qt Test runners, so it reports without either). The
     * worker waits for request bytes in 50 ms select() slices and the destructor shuts down the
     * connection being served, so a client that never finishes its request can't make it hang.
     */
    class FakeLlmServer {
    public:
        /** @brief One scripted response. */
        struct Reply {
            /** Status code. */
            int Status = 200;
            /** Extra headers ("Name: value"). */
            std::vector<std::string> Headers;
            /** Body chunks, sent in order. */
            std::vector<std::string> Chunks;
            /** Pause between chunks. */
            std::chrono::milliseconds Gap{0};
        };

        /** @brief One recorded request. */
        struct Recorded {
            /** Request line + headers, as received. */
            std::string Head;
            /** Body. */
            std::string Body;
        };

        FakeLlmServer() {
            FakeSock::Startup();
            Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in Addr{};
            Addr.sin_family = AF_INET;
            Addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            Addr.sin_port = 0;
            FakeSock::Length Len = sizeof(Addr);
            if (Listener == INVALID_SOCKET || bind(Listener, reinterpret_cast<sockaddr*>(&Addr), sizeof(Addr)) != 0 || listen(Listener, 8) != 0 ||
                getsockname(Listener, reinterpret_cast<sockaddr*>(&Addr), &Len) != 0) {
                std::fprintf(stderr, "FakeLlmServer: could not listen on 127.0.0.1 (socket error %d)\n", FakeSock::LastError());
                if (Listener != INVALID_SOCKET) {
                    FakeSock::Close(Listener);
                    Listener = INVALID_SOCKET;
                }
                return;
            }
            Port = ntohs(Addr.sin_port);
            Worker = std::thread([this] { Serve(); });
        }

        ~FakeLlmServer() {
            bStopping = true;
            if (Listener != INVALID_SOCKET) {
                FakeSock::WakeAccept(Listener);
                FakeSock::Close(Listener); // unblocks accept()
            }
            {
                // Unblocks a recv() or send() on the connection being served; the worker closes it.
                std::scoped_lock Lock(ClientMutex);
                if (Current != INVALID_SOCKET) {
                    shutdown(Current, FakeSock::Both);
                }
            }
            if (Worker.joinable()) {
                Worker.join();
            }
            FakeSock::Cleanup();
        }

        FakeLlmServer(const FakeLlmServer&) = delete;
        FakeLlmServer& operator=(const FakeLlmServer&) = delete;

        /** @brief True when the listening socket is up. */
        bool IsListening() const { return Port != 0; }

        /** @brief "http://127.0.0.1:<port>" plus Path. */
        std::string Url(const std::string& Path = {}) const { return "http://127.0.0.1:" + std::to_string(Port) + Path; }

        /** @brief Queues a response for the next connection. */
        void Push(Reply R) {
            std::scoped_lock Lock(Mutex);
            Script.push_back(std::move(R));
        }

        /** @brief Builds an SSE reply from complete event texts (each already "event: x\ndata: y\n\n"). */
        static Reply Sse(std::vector<std::string> Events, std::chrono::milliseconds Gap = std::chrono::milliseconds{0}) {
            Reply R;
            R.Headers = {"Content-Type: text/event-stream"};
            R.Chunks = std::move(Events);
            R.Gap = Gap;
            return R;
        }

        /** @brief Requests received so far. */
        std::vector<Recorded> Requests() const {
            std::scoped_lock Lock(Mutex);
            return Received;
        }

    private:
        void Serve() {
            while (!bStopping) {
                FakeSock::Handle Client = accept(Listener, nullptr, nullptr);
                if (Client == INVALID_SOCKET) {
                    return;
                }
                {
                    std::scoped_lock Lock(ClientMutex);
                    Current = Client;
                    if (bStopping) {
                        shutdown(Client, FakeSock::Both); // the destructor ran between accept and here
                    }
                }
                Recorded In = ReadRequest(Client, bStopping);
                Reply Out;
                {
                    std::scoped_lock Lock(Mutex);
                    Received.push_back(In);
                    if (!Script.empty()) {
                        Out = std::move(Script.front());
                        Script.pop_front();
                    } else {
                        Out.Status = 500;
                        Out.Chunks = {"{\"error\":{\"type\":\"api_error\",\"message\":\"no scripted reply\"}}"};
                    }
                }
                std::string Head = "HTTP/1.1 " + std::to_string(Out.Status) + " X\r\nConnection: close\r\n";
                bool bHasType = false;
                for (const std::string& H : Out.Headers) {
                    Head += H + "\r\n";
                    bHasType = bHasType || H.starts_with("Content-Type");
                }
                if (!bHasType) {
                    Head += "Content-Type: application/json\r\n";
                }
                Head += "\r\n";
                send(Client, Head.data(), static_cast<int>(Head.size()), FakeSock::SendFlags);
                for (const std::string& Chunk : Out.Chunks) {
                    if (Out.Gap.count() > 0) {
                        std::this_thread::sleep_for(Out.Gap);
                    }
                    send(Client, Chunk.data(), static_cast<int>(Chunk.size()), FakeSock::SendFlags);
                }
                shutdown(Client, FakeSock::Send);
                {
                    std::scoped_lock Lock(ClientMutex);
                    Current = INVALID_SOCKET;
                }
                FakeSock::Close(Client);
            }
        }

        static Recorded ReadRequest(FakeSock::Handle Client, const std::atomic<bool>& bStop) {
            std::string Data;
            char Buffer[8192];
            std::size_t HeadEnd = std::string::npos;
            std::size_t Want = 0;
            while (true) {
                // Wait in short select() slices, not in recv(): shutdown() from another thread
                // doesn't reliably wake a blocking recv() on Windows, so a stalled client would
                // keep the destructor in join().
                bool bReadable = false;
                while (!bReadable && !bStop) {
                    fd_set Readable;
                    FD_ZERO(&Readable);
                    FD_SET(Client, &Readable);
                    timeval Slice{0, 50'000};
                    const int Ready = select(FakeSock::SelectWidth(Client), &Readable, nullptr, nullptr, &Slice);
                    if (Ready == SOCKET_ERROR) {
                        break;
                    }
                    bReadable = Ready > 0;
                }
                if (!bReadable) {
                    break;
                }
                const int N = static_cast<int>(recv(Client, Buffer, sizeof(Buffer), 0));
                if (N <= 0) {
                    break;
                }
                Data.append(Buffer, static_cast<std::size_t>(N));
                if (HeadEnd == std::string::npos) {
                    HeadEnd = Data.find("\r\n\r\n");
                    if (HeadEnd != std::string::npos) {
                        std::string Lower = Data.substr(0, HeadEnd);
                        for (char& C : Lower) {
                            C = static_cast<char>(std::tolower(static_cast<unsigned char>(C)));
                        }
                        const std::size_t Cl = Lower.find("content-length:");
                        if (Cl != std::string::npos) {
                            // from_chars, not stoul: a malformed length must not throw on this
                            // thread (that would terminate the whole test run). Unparseable is 0.
                            std::size_t Pos = Cl + 15;
                            while (Pos < Lower.size() && (Lower[Pos] == ' ' || Lower[Pos] == '\t')) {
                                ++Pos;
                            }
                            std::size_t Parsed = 0;
                            const std::from_chars_result Parse = std::from_chars(Lower.data() + Pos, Lower.data() + Lower.size(), Parsed);
                            Want = Parse.ec == std::errc{} && Parsed <= (64u << 20) ? Parsed : 0;
                        }
                    }
                }
                if (HeadEnd != std::string::npos && Data.size() >= HeadEnd + 4 + Want) {
                    break;
                }
            }
            if (HeadEnd == std::string::npos) {
                return {Data, {}};
            }
            return {Data.substr(0, HeadEnd), Data.substr(HeadEnd + 4)};
        }

        FakeSock::Handle Listener = INVALID_SOCKET;
        int Port = 0;
        std::atomic<bool> bStopping{false};
        /** Guards Current between the worker and the destructor. */
        std::mutex ClientMutex;
        /** The connection being served, or INVALID_SOCKET. */
        FakeSock::Handle Current = INVALID_SOCKET;
        mutable std::mutex Mutex;
        std::deque<Reply> Script;
        std::vector<Recorded> Received;
        std::thread Worker;
    };
} // namespace unsignedhx::TestSupport
