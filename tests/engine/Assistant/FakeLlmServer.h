#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

namespace unsignedhx::TestSupport {
    /**
     * @brief A tiny HTTP/1.1 server on 127.0.0.1 that replays scripted responses: the "local fake
     *        provider" the assistant tests talk to (no real API key, no network).
     *
     * Each accepted connection reads one request (headers + Content-Length body), records it, and
     * answers with the next scripted response: status, headers, then the body in the given chunks
     * (with an optional pause between them, so SSE really streams). Connection: close.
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
            WSADATA Data{};
            WSAStartup(MAKEWORD(2, 2), &Data);
            Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in Addr{};
            Addr.sin_family = AF_INET;
            Addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            Addr.sin_port = 0;
            bind(Listener, reinterpret_cast<sockaddr*>(&Addr), sizeof(Addr));
            listen(Listener, 8);
            int Len = sizeof(Addr);
            getsockname(Listener, reinterpret_cast<sockaddr*>(&Addr), &Len);
            Port = ntohs(Addr.sin_port);
            Worker = std::thread([this] { Serve(); });
        }

        ~FakeLlmServer() {
            bStopping = true;
            closesocket(Listener);
            if (Worker.joinable()) {
                Worker.join();
            }
            WSACleanup();
        }

        FakeLlmServer(const FakeLlmServer&) = delete;
        FakeLlmServer& operator=(const FakeLlmServer&) = delete;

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
                SOCKET Client = accept(Listener, nullptr, nullptr);
                if (Client == INVALID_SOCKET) {
                    return;
                }
                Recorded In = ReadRequest(Client);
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
                send(Client, Head.data(), static_cast<int>(Head.size()), 0);
                for (const std::string& Chunk : Out.Chunks) {
                    if (Out.Gap.count() > 0) {
                        std::this_thread::sleep_for(Out.Gap);
                    }
                    send(Client, Chunk.data(), static_cast<int>(Chunk.size()), 0);
                }
                shutdown(Client, SD_SEND);
                closesocket(Client);
            }
        }

        static Recorded ReadRequest(SOCKET Client) {
            std::string Data;
            char Buffer[8192];
            std::size_t HeadEnd = std::string::npos;
            std::size_t Want = 0;
            while (true) {
                const int N = recv(Client, Buffer, sizeof(Buffer), 0);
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
                            Want = static_cast<std::size_t>(std::stoul(Lower.substr(Cl + 15)));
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

        SOCKET Listener = INVALID_SOCKET;
        int Port = 0;
        std::atomic<bool> bStopping{false};
        mutable std::mutex Mutex;
        std::deque<Reply> Script;
        std::vector<Recorded> Received;
        std::thread Worker;
    };
} // namespace unsignedhx::TestSupport
