#pragma once
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "engine/Public/Api/IAndroidHost.h"

namespace unsignedhx::test {

    /**
     * @brief In-memory IAndroidHost for host-side tests (ADR-0251).
     *
     * The "Keystore" is NOT cryptography: it XORs with a keystream derived from a per-alias
     * secret and the IV, and the tag is an FNV-1a hash over alias, IV, AAD and ciphertext. That
     * is enough to test the engine's envelope, AAD binding, lost-key and tamper handling.
     * Network changes are pushed with PushNetwork; the listener runs on the calling thread.
     */
    class FakeAndroidHost : public IAndroidHost {
    public:
        // --- knobs for tests ---
        HostKeyLevel Level = HostKeyLevel::Tee;
        std::optional<HostProxy> Proxy;
        std::vector<std::vector<std::uint8_t>> Roots;
        std::vector<HostExitReason> ExitReasons;
        /** The fake's tag length, the same as the Keystore's GCM tag. */
        static constexpr std::size_t TagBytes = 16;

        /** @brief Changes the network and calls the listener, as `registerDefaultNetworkCallback` would. */
        void PushNetwork(const HostNetworkState& State) {
            NetworkListener Copy;
            {
                std::scoped_lock Lock(Mutex);
                Network = State;
                Copy = Listener;
                ++ActiveCalls;
            }
            if (Copy) {
                Copy(State);
            }
            std::scoped_lock Lock(Mutex);
            --ActiveCalls;
            Idle.notify_all();
        }
        /** @brief Simulates a factory reset or an invalidated key. */
        void LoseKey(const std::string& Alias) {
            std::scoped_lock Lock(Mutex);
            Keys.erase(Alias);
        }
        bool HasListener() {
            std::scoped_lock Lock(Mutex);
            return static_cast<bool>(Listener);
        }
        std::vector<std::pair<std::string, int>> Attached() {
            std::scoped_lock Lock(Mutex);
            return JsBoxes;
        }

        // --- IAndroidHost ---
        Result<HostSealed> Seal(std::string_view KeyAlias, std::span<const std::uint8_t> Plaintext, std::span<const std::uint8_t> Aad) override {
            if (KeyAlias.empty()) {
                return MakeError(ErrorCode::InvalidArgument, "empty key alias");
            }
            std::scoped_lock Lock(Mutex);
            auto [It, bNew] = Keys.try_emplace(std::string(KeyAlias), NextKeySecret++);
            HostSealed Out{.Level = Level, .Iv = MakeIv(NextIv++), .CiphertextWithTag = {}};
            Out.CiphertextWithTag.assign(Plaintext.begin(), Plaintext.end());
            Xor(Out.CiphertextWithTag, It->second, Out.Iv);
            AppendTag(Out.CiphertextWithTag, KeyAlias, It->second, Out.Iv, Aad);
            return Out;
        }
        Result<std::vector<std::uint8_t>> Open(std::string_view KeyAlias, std::span<const std::uint8_t> Iv, std::span<const std::uint8_t> CiphertextWithTag,
                                               std::span<const std::uint8_t> Aad) override {
            std::scoped_lock Lock(Mutex);
            const auto It = Keys.find(std::string(KeyAlias));
            if (It == Keys.end()) {
                return MakeError(ErrorCode::NotFound, "no such key");
            }
            if (Iv.size() != 12 || CiphertextWithTag.size() < TagBytes) {
                return MakeError(ErrorCode::CryptoError, "malformed");
            }
            std::vector<std::uint8_t> Body(CiphertextWithTag.begin(), CiphertextWithTag.end() - TagBytes);
            std::vector<std::uint8_t> Check = Body;
            AppendTag(Check, KeyAlias, It->second, Iv, Aad);
            if (!std::equal(Check.end() - TagBytes, Check.end(), CiphertextWithTag.end() - TagBytes)) {
                return MakeError(ErrorCode::CryptoError, "tag mismatch");
            }
            Xor(Body, It->second, Iv);
            return Body;
        }
        Result<void> DeleteKey(std::string_view KeyAlias) override {
            std::scoped_lock Lock(Mutex);
            Keys.erase(std::string(KeyAlias));
            return {};
        }
        HostNetworkState CurrentNetwork() override {
            std::scoped_lock Lock(Mutex);
            return Network;
        }
        void SetNetworkListener(NetworkListener NewListener) override {
            std::unique_lock Lock(Mutex);
            Listener = std::move(NewListener);
            Idle.wait(Lock, [this] { return ActiveCalls == 0; }); // the contract: no old call still running
        }
        std::optional<HostProxy> DefaultProxy() override { return Proxy; }
        Result<std::vector<std::vector<std::uint8_t>>> SystemCaRoots() override { return Roots; }
        Result<void> AttachJsBox(std::string_view Instance, int SocketFd) override {
            std::scoped_lock Lock(Mutex);
            JsBoxes.emplace_back(std::string(Instance), SocketFd);
            return {};
        }
        void DetachJsBox(std::string_view Instance) override {
            std::scoped_lock Lock(Mutex);
            std::erase_if(JsBoxes, [&](const auto& B) { return B.first == Instance; });
        }
        std::vector<HostExitReason> RecentExitReasons() override { return ExitReasons; }

    private:
        static std::vector<std::uint8_t> MakeIv(std::uint64_t N) {
            std::vector<std::uint8_t> Iv(12, 0);
            for (int B = 0; B < 8; ++B) {
                Iv[static_cast<std::size_t>(B)] = static_cast<std::uint8_t>(N >> (8 * B));
            }
            return Iv;
        }
        static std::uint64_t Fnv(std::uint64_t H, std::span<const std::uint8_t> Bytes) {
            for (const std::uint8_t B : Bytes) {
                H = (H ^ B) * 0x100000001b3ull;
            }
            return H;
        }
        static void Xor(std::vector<std::uint8_t>& Data, std::uint64_t Secret, std::span<const std::uint8_t> Iv) {
            std::uint64_t State = Fnv(0xcbf29ce484222325ull ^ Secret, Iv);
            for (std::uint8_t& B : Data) {
                State = State * 6364136223846793005ull + 1442695040888963407ull;
                B = static_cast<std::uint8_t>(B ^ static_cast<std::uint8_t>(State >> 56));
            }
        }
        static void AppendTag(std::vector<std::uint8_t>& Data, std::string_view Alias, std::uint64_t Secret, std::span<const std::uint8_t> Iv,
                              std::span<const std::uint8_t> Aad) {
            std::uint64_t H = 0xcbf29ce484222325ull ^ Secret;
            H = Fnv(H, std::span(reinterpret_cast<const std::uint8_t*>(Alias.data()), Alias.size()));
            H = Fnv(H, Iv);
            H = Fnv(H, Aad);
            H = Fnv(H, Data);
            const std::uint64_t H2 = Fnv(H ^ 0x9e3779b97f4a7c15ull, Data);
            for (int B = 0; B < 8; ++B) {
                Data.push_back(static_cast<std::uint8_t>(H >> (8 * B)));
            }
            for (int B = 0; B < 8; ++B) {
                Data.push_back(static_cast<std::uint8_t>(H2 >> (8 * B)));
            }
        }

        std::mutex Mutex;
        std::condition_variable Idle;
        int ActiveCalls = 0;
        std::map<std::string, std::uint64_t> Keys;
        std::uint64_t NextKeySecret = 0x5eed;
        std::uint64_t NextIv = 1;
        HostNetworkState Network;
        NetworkListener Listener;
        std::vector<std::pair<std::string, int>> JsBoxes;
    };

} // namespace unsignedhx::test
