#include "engine/Public/Crypto/X25519.h"

#include <windows.h>

#include <bcrypt.h>

// X25519 over GF(2^255 - 19), TweetNaCl-style (the same field arithmetic as Ed25519.cpp): a field
// element is 16 limbs of 16 bits in int64. The ladder runs the same instructions whatever the
// scalar: conditional swaps are masks, never branches.

namespace unsignedhx::X25519 {

namespace {
    using Fe = std::int64_t[16];

    /** (A - 2) / 4 = 121665, as a field element. */
    constexpr std::int64_t A24[16] = {0xDB41, 1};

    void Carry(std::int64_t* O) {
        for (int I = 0; I < 16; ++I) {
            O[I] += (std::int64_t{1} << 16);
            const std::int64_t C = O[I] >> 16;
            O[(I + 1) * (I < 15)] += C - 1 + 37 * (C - 1) * (I == 15);
            O[I] -= C * (std::int64_t{1} << 16);
        }
    }

    /** Swaps P and Q when B is 1, in constant time. */
    void Select(std::int64_t* P, std::int64_t* Q, const std::int64_t B) {
        const std::int64_t Mask = ~(B - 1);
        for (int I = 0; I < 16; ++I) {
            const std::int64_t T = Mask & (P[I] ^ Q[I]);
            P[I] ^= T;
            Q[I] ^= T;
        }
    }

    void Pack(std::uint8_t* Out, const std::int64_t* N) {
        Fe M{};
        Fe T{};
        for (int I = 0; I < 16; ++I) {
            T[I] = N[I];
        }
        Carry(T);
        Carry(T);
        Carry(T);
        for (int J = 0; J < 2; ++J) {
            M[0] = T[0] - 0xffed;
            for (int I = 1; I < 15; ++I) {
                M[I] = T[I] - 0xffff - ((M[I - 1] >> 16) & 1);
                M[I - 1] &= 0xffff;
            }
            M[15] = T[15] - 0x7fff - ((M[14] >> 16) & 1);
            const std::int64_t B = (M[15] >> 16) & 1;
            M[14] &= 0xffff;
            Select(T, M, 1 - B);
        }
        for (int I = 0; I < 16; ++I) {
            Out[2 * I] = static_cast<std::uint8_t>(T[I] & 0xff);
            Out[2 * I + 1] = static_cast<std::uint8_t>(T[I] >> 8);
        }
    }

    void Unpack(std::int64_t* O, const std::uint8_t* N) {
        for (int I = 0; I < 16; ++I) {
            O[I] = N[2 * I] + (static_cast<std::int64_t>(N[2 * I + 1]) << 8);
        }
        O[15] &= 0x7fff; // the top bit of u is ignored (RFC 7748 §5)
    }

    void Add(std::int64_t* O, const std::int64_t* A, const std::int64_t* B) {
        for (int I = 0; I < 16; ++I) {
            O[I] = A[I] + B[I];
        }
    }

    void Sub(std::int64_t* O, const std::int64_t* A, const std::int64_t* B) {
        for (int I = 0; I < 16; ++I) {
            O[I] = A[I] - B[I];
        }
    }

    void Mul(std::int64_t* O, const std::int64_t* A, const std::int64_t* B) {
        std::int64_t T[31] = {0};
        for (int I = 0; I < 16; ++I) {
            for (int J = 0; J < 16; ++J) {
                T[I + J] += A[I] * B[J];
            }
        }
        for (int I = 0; I < 15; ++I) {
            T[I] += 38 * T[I + 16];
        }
        for (int I = 0; I < 16; ++I) {
            O[I] = T[I];
        }
        Carry(O);
        Carry(O);
    }

    void Square(std::int64_t* O, const std::int64_t* A) { Mul(O, A, A); }

    void Invert(std::int64_t* O, const std::int64_t* In) {
        Fe C{};
        for (int I = 0; I < 16; ++I) {
            C[I] = In[I];
        }
        for (int A = 253; A >= 0; --A) {
            Square(C, C);
            if (A != 2 && A != 4) {
                Mul(C, C, In);
            }
        }
        for (int I = 0; I < 16; ++I) {
            O[I] = C[I];
        }
    }
} // namespace

PublicKey ScalarMult(const PrivateKey& Scalar, const PublicKey& U) {
    std::uint8_t Z[32];
    for (int I = 0; I < 31; ++I) {
        Z[I] = Scalar[I];
    }
    Z[31] = static_cast<std::uint8_t>((Scalar[31] & 127) | 64);
    Z[0] &= 248;
    Fe X{};
    Unpack(X, U.data());
    Fe A{};
    Fe B{};
    Fe C{};
    Fe D{};
    Fe E{};
    Fe F{};
    for (int I = 0; I < 16; ++I) {
        B[I] = X[I];
    }
    A[0] = 1;
    D[0] = 1;
    for (int I = 254; I >= 0; --I) {
        const std::int64_t R = (Z[I >> 3] >> (I & 7)) & 1;
        Select(A, B, R);
        Select(C, D, R);
        Add(E, A, C);
        Sub(A, A, C);
        Add(C, B, D);
        Sub(B, B, D);
        Square(D, E);
        Square(F, A);
        Mul(A, C, A);
        Mul(C, B, E);
        Add(E, A, C);
        Sub(A, A, C);
        Square(B, A);
        Sub(C, D, F);
        Mul(A, C, A24);
        Add(A, A, D);
        Mul(C, C, A);
        Mul(A, D, F);
        Mul(D, B, X);
        Square(B, E);
        Select(A, B, R);
        Select(C, D, R);
    }
    Invert(C, C);
    Mul(A, A, C);
    PublicKey Out{};
    Pack(Out.data(), A);
    SecureZeroMemory(Z, sizeof(Z));
    return Out;
}

PublicKey DerivePublicKey(const PrivateKey& Scalar) {
    PublicKey Base{};
    Base[0] = 9;
    return ScalarMult(Scalar, Base);
}

Result<PrivateKey> GeneratePrivateKey() {
    PrivateKey Out{};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, Out.data(), static_cast<ULONG>(Out.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        return MakeError(ErrorCode::CryptoError, "BCryptGenRandom failed");
    }
    return Out;
}

Result<PublicKey> SharedSecret(const PrivateKey& Mine, const PublicKey& Theirs) {
    const PublicKey Shared = ScalarMult(Mine, Theirs);
    std::uint8_t Any = 0;
    for (const std::uint8_t Byte : Shared) {
        Any |= Byte;
    }
    if (Any == 0) {
        return MakeError(ErrorCode::CryptoError, "low-order X25519 key");
    }
    return Shared;
}

} // namespace unsignedhx::X25519
