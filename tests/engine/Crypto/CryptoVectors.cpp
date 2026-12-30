#include "tests/engine/Crypto/CryptoVectors.h"

#include <cstdint>
#include <span>
#include <string_view>

#include "engine/Public/Crypto/AesGcm.h"
#include "engine/Public/Crypto/Hash.h"

// Sources: FIPS 180-2 appendix examples and the NIST "SHA examples" for the digests; RFC 4231
// for HMAC-SHA256; RFC 5869 appendix A for HKDF; McGrew and Viega, "The Galois/Counter Mode of
// Operation", test cases 13 to 16 (256-bit key). Each expected value was also recomputed with an
// independent implementation (Python hashlib/hmac and pyca/cryptography) when the suite was written.

namespace unsignedhx::Testing::CryptoVectors {

namespace {
    std::vector<std::uint8_t> FromHex(const std::string_view Hex) {
        std::vector<std::uint8_t> Out;
        Out.reserve(Hex.size() / 2);
        const auto Nibble = [](const char C) -> std::uint8_t {
            if (C >= '0' && C <= '9') {
                return static_cast<std::uint8_t>(C - '0');
            }
            return static_cast<std::uint8_t>(C - 'a' + 10);
        };
        for (std::size_t I = 0; I + 1 < Hex.size(); I += 2) {
            Out.push_back(static_cast<std::uint8_t>((Nibble(Hex[I]) << 4) | Nibble(Hex[I + 1])));
        }
        return Out;
    }

    std::vector<std::uint8_t> Bytes(const std::string_view Text) { return {Text.begin(), Text.end()}; }

    std::vector<std::uint8_t> Repeated(const std::uint8_t Value, const std::size_t Count) { return std::vector<std::uint8_t>(Count, Value); }

    std::vector<std::uint8_t> Counting(const unsigned From, const unsigned To) {
        std::vector<std::uint8_t> Out;
        for (unsigned I = From; I < To; ++I) {
            Out.push_back(static_cast<std::uint8_t>(I));
        }
        return Out;
    }

    void Expect(std::vector<std::string>& Failures, const std::string_view Name, const std::string& Actual, const std::string_view Expected) {
        if (Actual != Expected) {
            Failures.push_back(std::string(Name) + ": got " + Actual + ", expected " + std::string(Expected));
        }
    }

    void ExpectTrue(std::vector<std::string>& Failures, const std::string_view Name, const bool bCondition) {
        if (!bCondition) {
            Failures.push_back(std::string(Name) + ": failed");
        }
    }

    constexpr std::string_view Message448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    constexpr std::string_view Message896 =
        "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
} // namespace

std::vector<std::string> CheckHashes() {
    std::vector<std::string> F;
    const std::vector<std::uint8_t> Million = Repeated('a', 1'000'000);
    const std::vector<std::uint8_t> Empty;

    Expect(F, "SHA-1 empty", Hash::ToHex(Hash::Sha1(std::span<const std::uint8_t>(Empty))), "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    Expect(F, "SHA-1 abc", Hash::ToHex(Hash::Sha1("abc")), "a9993e364706816aba3e25717850c26c9cd0d89d");
    Expect(F, "SHA-1 448", Hash::ToHex(Hash::Sha1(Message448)), "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    Expect(F, "SHA-1 896", Hash::ToHex(Hash::Sha1(Message896)), "a49b2446a02c645bf419f995b67091253a04a259");
    Expect(F, "SHA-1 million a", Hash::ToHex(Hash::Sha1(std::span<const std::uint8_t>(Million))), "34aa973cd4c4daa4f61eeb2bdbad27316534016f");

    Expect(F, "SHA-256 empty", Hash::ToHex(Hash::Sha256(std::span<const std::uint8_t>(Empty))),
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    Expect(F, "SHA-256 abc", Hash::ToHex(Hash::Sha256("abc")), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    Expect(F, "SHA-256 448", Hash::ToHex(Hash::Sha256(Message448)), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    Expect(F, "SHA-256 896", Hash::ToHex(Hash::Sha256(Message896)), "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
    Expect(F, "SHA-256 million a", Hash::ToHex(Hash::Sha256(std::span<const std::uint8_t>(Million))),
           "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    Expect(F, "SHA-512 empty", Hash::ToHex(Hash::Sha512(Empty)),
           "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");
    Expect(F, "SHA-512 abc", Hash::ToHex(Hash::Sha512(Bytes("abc"))),
           "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    Expect(F, "SHA-512 448", Hash::ToHex(Hash::Sha512(Bytes(Message448))),
           "204a8fc6dda82f0a0ced7beb8e08a41657c16ef468b228a8279be331a703c33596fd15c13b1b07f9aa1d3bea57789ca031ad85c7a71dd70354ec631238ca3445");
    Expect(F, "SHA-512 896", Hash::ToHex(Hash::Sha512(Bytes(Message896))),
           "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909");
    Expect(F, "SHA-512 million a", Hash::ToHex(Hash::Sha512(Million)),
           "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973ebde0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b");
    return F;
}

std::vector<std::string> CheckHmac() {
    std::vector<std::string> F;
    struct Case {
        const char* Name;
        std::vector<std::uint8_t> Key;
        std::vector<std::uint8_t> Data;
        const char* Mac;
    };
    const Case Cases[] = {
        {"RFC 4231 case 1", Repeated(0x0b, 20), Bytes("Hi There"), "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"},
        {"RFC 4231 case 2", Bytes("Jefe"), Bytes("what do ya want for nothing?"), "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"},
        {"RFC 4231 case 3", Repeated(0xaa, 20), Repeated(0xdd, 50), "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"},
        {"RFC 4231 case 4", Counting(1, 26), Repeated(0xcd, 50), "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b"},
        {"RFC 4231 case 6 (key over the block size)", Repeated(0xaa, 131), Bytes("Test Using Larger Than Block-Size Key - Hash Key First"),
         "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"},
        {"RFC 4231 case 7 (key and data over the block size)", Repeated(0xaa, 131),
         Bytes("This is a test using a larger than block-size key and a larger than block-size data. The key needs to be hashed before being "
               "used by the HMAC algorithm."),
         "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2"},
        {"empty key and message", {}, {}, "b613679a0814d9ec772f95d778c35fc5ff1697c493715653c6c712144292c5ad"},
    };
    for (const Case& C : Cases) {
        const Result<std::array<std::uint8_t, 32>> Mac = Hash::HmacSha256(C.Key, C.Data);
        if (!Mac) {
            F.push_back(std::string(C.Name) + ": " + Mac.error().Message);
            continue;
        }
        Expect(F, C.Name, Hash::ToHex(*Mac), C.Mac);
    }
    return F;
}

std::vector<std::string> CheckHkdf() {
    std::vector<std::string> F;
    const auto Check = [&F](const char* Name, const std::vector<std::uint8_t>& Ikm, const std::vector<std::uint8_t>& Salt,
                            const std::vector<std::uint8_t>& InfoBytes, const std::size_t Length, const std::string_view Okm) {
        const std::string Info(InfoBytes.begin(), InfoBytes.end());
        const Result<std::vector<std::uint8_t>> Out = Hash::HkdfSha256(Ikm, Salt, Info, Length);
        if (!Out) {
            F.push_back(std::string(Name) + ": " + Out.error().Message);
            return;
        }
        Expect(F, Name, Hash::ToHex(*Out), Okm);
    };
    Check("RFC 5869 case 1", Repeated(0x0b, 22), Counting(0x00, 0x0d), Counting(0xf0, 0xfa), 42,
          "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");
    Check("RFC 5869 case 2 (long inputs)", Counting(0x00, 0x50), Counting(0x60, 0xb0), Counting(0xb0, 0x100), 82,
          "b11e398dc80327a1c8e7f78c596a49344f012eda2d4efad8a050cc4c19afa97c59045a99cac7827271cb41c65e590e09da3275600c2f09b8367793a9aca3db71cc30c58179ec3e"
          "87c14c01d5c1f3434f1d87");
    Check("RFC 5869 case 3 (no salt, no info)", Repeated(0x0b, 22), {}, {}, 42,
          "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8");
    const std::vector<std::uint8_t> Ikm = Repeated(0x0b, 22);
    ExpectTrue(F, "HKDF length 0 refused", !Hash::HkdfSha256(Ikm, {}, "", 0));
    ExpectTrue(F, "HKDF length 255*32 allowed", Hash::HkdfSha256(Ikm, {}, "", 255 * 32).has_value());
    ExpectTrue(F, "HKDF length 255*32+1 refused", !Hash::HkdfSha256(Ikm, {}, "", 255 * 32 + 1));
    return F;
}

std::vector<std::string> CheckAesGcm() {
    std::vector<std::string> F;
    struct Case {
        const char* Name;
        const char* Key;
        const char* Nonce;
        const char* Plain;
        const char* Aad;
        const char* Sealed; // ciphertext || tag
    };
    constexpr const char* Key15 = "feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308";
    constexpr const char* Nonce15 = "cafebabefacedbaddecaf888";
    constexpr const char* Plain15 =
        "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b391aafd255";
    const Case Cases[] = {
        {"GCM case 13 (empty)", "0000000000000000000000000000000000000000000000000000000000000000", "000000000000000000000000", "", "",
         "530f8afbc74536b9a963b4f1c4cb738b"},
        {"GCM case 14", "0000000000000000000000000000000000000000000000000000000000000000", "000000000000000000000000",
         "00000000000000000000000000000000", "", "cea7403d4d606b6e074ec5d3baf39d18d0d1c8a799996bf0265b98b5d48ab919"},
        {"GCM case 15", Key15, Nonce15, Plain15, "",
         "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662898015ad"
         "b094dac5d93471bdec1a502270e3cc6c"},
        {"GCM case 16 (AAD, partial block)", Key15, Nonce15,
         "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39",
         "feedfacedeadbeeffeedfacedeadbeefabaddad2",
         "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662"
         "76fc6ece0f4e1768cddf8853bb2d551b"},
    };
    for (const Case& C : Cases) {
        Result<AesGcm> Cipher = AesGcm::Create(FromHex(C.Key));
        if (!Cipher) {
            F.push_back(std::string(C.Name) + ": " + Cipher.error().Message);
            continue;
        }
        const std::vector<std::uint8_t> Nonce = FromHex(C.Nonce), Plain = FromHex(C.Plain), Aad = FromHex(C.Aad);
        const Result<std::vector<std::uint8_t>> Sealed = Cipher->Seal(Nonce, Aad, Plain);
        if (!Sealed) {
            F.push_back(std::string(C.Name) + " seal: " + Sealed.error().Message);
            continue;
        }
        Expect(F, C.Name, Hash::ToHex(*Sealed), C.Sealed);
        const Result<std::vector<std::uint8_t>> Opened = Cipher->Open(Nonce, Aad, *Sealed);
        ExpectTrue(F, std::string(C.Name) + " opens", Opened && *Opened == Plain);
        std::vector<std::uint8_t> Tampered = *Sealed;
        Tampered.back() ^= 0x01;
        ExpectTrue(F, std::string(C.Name) + " refuses a flipped tag bit", !Cipher->Open(Nonce, Aad, Tampered));
    }
    return F;
}

std::vector<std::string> CheckAll() {
    std::vector<std::string> All;
    for (std::vector<std::string> (*Check)() : {&CheckHashes, &CheckHmac, &CheckHkdf, &CheckAesGcm}) {
        std::vector<std::string> F = Check();
        All.insert(All.end(), F.begin(), F.end());
    }
    return All;
}

} // namespace unsignedhx::Testing::CryptoVectors
