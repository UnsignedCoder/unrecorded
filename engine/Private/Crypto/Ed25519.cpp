#include "engine/Public/Crypto/Ed25519.h"

#include <vector>

#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Crypto/SecureMemory.h"

// Ed25519 over GF(2^255 - 19), TweetNaCl-style: a field element is 16 limbs of 16 bits held in
// int64 (headroom for lazy carries). Every operation on secret data runs the same instruction
// sequence whatever the values: conditional swaps are masks, never branches.

namespace unsignedhx::Ed25519 {

namespace {
    /** One field element, little-endian 16-bit limbs. */
    using Fe = std::int64_t[16];

    constexpr std::int64_t Gf0[16] = {0};
    constexpr std::int64_t Gf1[16] = {1};
    /** d = -121665/121666. */
    constexpr std::int64_t CurveD[16] = {0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
                                         0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203};
    /** 2d. */
    constexpr std::int64_t CurveD2[16] = {0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
                                          0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406};
    /** Base point x. */
    constexpr std::int64_t BaseX[16] = {0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
                                        0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169};
    /** Base point y = 4/5. */
    constexpr std::int64_t BaseY[16] = {0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
                                        0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666};
    /** sqrt(-1). */
    constexpr std::int64_t SqrtM1[16] = {0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
                                         0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83};
    /** Group order L, little-endian bytes. */
    constexpr std::int64_t OrderL[32] = {0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
                                         0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0x10};

    void Set(Fe Out, const std::int64_t* In) {
        for (int I = 0; I < 16; ++I) {
            Out[I] = In[I];
        }
    }

    void Carry(Fe O) {
        for (int I = 0; I < 16; ++I) {
            O[I] += (std::int64_t{1} << 16);
            const std::int64_t C = O[I] >> 16;
            // Limb 15 wraps into limb 0 times 38 (2^256 = 38 mod p); the +2^16/-1 keeps limbs non-negative.
            O[(I + 1) * (I < 15)] += C - 1 + 37 * (C - 1) * (I == 15);
            O[I] -= C * (std::int64_t{1} << 16);
        }
    }

    /** Swaps P and Q when B is 1, in constant time. */
    void Select(Fe P, Fe Q, const int B) {
        const std::int64_t Mask = ~(static_cast<std::int64_t>(B) - 1);
        for (int I = 0; I < 16; ++I) {
            const std::int64_t T = Mask & (P[I] ^ Q[I]);
            P[I] ^= T;
            Q[I] ^= T;
        }
    }

    void Pack(std::uint8_t* Out, const Fe N) {
        Fe M;
        Fe T;
        Set(T, N);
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
            const int B = static_cast<int>((M[15] >> 16) & 1);
            M[14] &= 0xffff;
            Select(T, M, 1 - B);
        }
        for (int I = 0; I < 16; ++I) {
            Out[2 * I] = static_cast<std::uint8_t>(T[I] & 0xff);
            Out[2 * I + 1] = static_cast<std::uint8_t>((T[I] >> 8) & 0xff);
        }
    }

    /** Constant-time byte comparison; true if different. */
    bool Differ32(const std::uint8_t* A, const std::uint8_t* B) {
        unsigned Diff = 0;
        for (int I = 0; I < 32; ++I) {
            Diff |= static_cast<unsigned>(A[I] ^ B[I]);
        }
        return Diff != 0;
    }

    bool NotEqual(const Fe A, const Fe B) {
        std::uint8_t C[32];
        std::uint8_t D[32];
        Pack(C, A);
        Pack(D, B);
        return Differ32(C, D);
    }

    std::uint8_t Parity(const Fe A) {
        std::uint8_t D[32];
        Pack(D, A);
        return D[0] & 1;
    }

    void Unpack(Fe Out, const std::uint8_t* In) {
        for (int I = 0; I < 16; ++I) {
            Out[I] = In[2 * I] + (static_cast<std::int64_t>(In[2 * I + 1]) << 8);
        }
        Out[15] &= 0x7fff;
    }

    void Add(Fe O, const Fe A, const Fe B) {
        for (int I = 0; I < 16; ++I) {
            O[I] = A[I] + B[I];
        }
    }

    void Sub(Fe O, const Fe A, const Fe B) {
        for (int I = 0; I < 16; ++I) {
            O[I] = A[I] - B[I];
        }
    }

    void Mul(Fe O, const Fe A, const Fe B) {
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

    void Square(Fe O, const Fe A) { Mul(O, A, A); }

    /** O = I^(p-2) (inverse). */
    void Invert(Fe O, const Fe In) {
        Fe C;
        Set(C, In);
        for (int A = 253; A >= 0; --A) {
            Square(C, C);
            if (A != 2 && A != 4) {
                Mul(C, C, In);
            }
        }
        Set(O, C);
    }

    /** O = I^((p-5)/8) (square-root helper). */
    void Pow2523(Fe O, const Fe In) {
        Fe C;
        Set(C, In);
        for (int A = 250; A >= 0; --A) {
            Square(C, C);
            if (A != 1) {
                Mul(C, C, In);
            }
        }
        Set(O, C);
    }

    /** An extended-coordinates point (X, Y, Z, T). */
    struct Point {
        Fe V[4];
    };

    void PointAdd(Point& P, const Point& Q) {
        Fe A, B, C, D, T, E, F, G, H;
        Sub(A, P.V[1], P.V[0]);
        Sub(T, Q.V[1], Q.V[0]);
        Mul(A, A, T);
        Add(B, P.V[0], P.V[1]);
        Add(T, Q.V[0], Q.V[1]);
        Mul(B, B, T);
        Mul(C, P.V[3], Q.V[3]);
        Mul(C, C, CurveD2);
        Mul(D, P.V[2], Q.V[2]);
        Add(D, D, D);
        Sub(E, B, A);
        Sub(F, D, C);
        Add(G, D, C);
        Add(H, B, A);
        Mul(P.V[0], E, F);
        Mul(P.V[1], H, G);
        Mul(P.V[2], G, F);
        Mul(P.V[3], E, H);
    }

    void PointSwap(Point& P, Point& Q, const std::uint8_t B) {
        for (int I = 0; I < 4; ++I) {
            Select(P.V[I], Q.V[I], B);
        }
    }

    void PointPack(std::uint8_t* Out, const Point& P) {
        Fe Tx, Ty, Zi;
        Invert(Zi, P.V[2]);
        Mul(Tx, P.V[0], Zi);
        Mul(Ty, P.V[1], Zi);
        Pack(Out, Ty);
        Out[31] ^= static_cast<std::uint8_t>(Parity(Tx) << 7);
    }

    /** P = S * Q, constant time in S (all 256 bits, swap-add-double-swap). Q is clobbered. */
    void ScalarMult(Point& P, Point& Q, const std::uint8_t* S) {
        Set(P.V[0], Gf0);
        Set(P.V[1], Gf1);
        Set(P.V[2], Gf1);
        Set(P.V[3], Gf0);
        for (int I = 255; I >= 0; --I) {
            const auto B = static_cast<std::uint8_t>((S[I / 8] >> (I & 7)) & 1);
            PointSwap(P, Q, B);
            PointAdd(Q, P);
            PointAdd(P, P);
            PointSwap(P, Q, B);
        }
    }

    void ScalarBase(Point& P, const std::uint8_t* S) {
        Point Q;
        Set(Q.V[0], BaseX);
        Set(Q.V[1], BaseY);
        Set(Q.V[2], Gf1);
        Mul(Q.V[3], BaseX, BaseY);
        ScalarMult(P, Q, S);
    }

    /** R = X mod L (X is 64 limbs of up to ~2^?; consumed). */
    void ModL(std::uint8_t* R, std::int64_t X[64]) {
        std::int64_t CarryV = 0;
        for (int I = 63; I >= 32; --I) {
            CarryV = 0;
            int J = I - 32;
            for (; J < I - 12; ++J) {
                X[J] += CarryV - 16 * X[I] * OrderL[J - (I - 32)];
                CarryV = (X[J] + 128) >> 8;
                X[J] -= CarryV * 256;
            }
            X[J] += CarryV;
            X[I] = 0;
        }
        CarryV = 0;
        for (int J = 0; J < 32; ++J) {
            X[J] += CarryV - (X[31] >> 4) * OrderL[J];
            CarryV = X[J] >> 8;
            X[J] &= 255;
        }
        for (int J = 0; J < 32; ++J) {
            X[J] -= CarryV * OrderL[J];
        }
        for (int I = 0; I < 32; ++I) {
            X[I + 1] += X[I] >> 8;
            R[I] = static_cast<std::uint8_t>(X[I] & 255);
        }
    }

    /** Reduces a 64-byte hash mod L into its first 32 bytes. */
    void Reduce(std::uint8_t* R) {
        std::int64_t X[64];
        for (int I = 0; I < 64; ++I) {
            X[I] = R[I];
        }
        for (int I = 0; I < 64; ++I) {
            R[I] = 0;
        }
        ModL(R, X);
    }

    /** Decodes a public key and negates it (-A), for the verify equation. False if not on the curve. */
    bool UnpackNeg(Point& R, const std::uint8_t* P) {
        Fe T, Chk, Num, Den, Den2, Den4, Den6;
        Set(R.V[2], Gf1);
        Unpack(R.V[1], P);
        Square(Num, R.V[1]);
        Mul(Den, Num, CurveD);
        Sub(Num, Num, R.V[2]);
        Add(Den, R.V[2], Den);
        Square(Den2, Den);
        Square(Den4, Den2);
        Mul(Den6, Den4, Den2);
        Mul(T, Den6, Num);
        Mul(T, T, Den);
        Pow2523(T, T);
        Mul(T, T, Num);
        Mul(T, T, Den);
        Mul(T, T, Den);
        Mul(R.V[0], T, Den);
        Square(Chk, R.V[0]);
        Mul(Chk, Chk, Den);
        if (NotEqual(Chk, Num)) {
            Mul(R.V[0], R.V[0], SqrtM1);
        }
        Square(Chk, R.V[0]);
        Mul(Chk, Chk, Den);
        if (NotEqual(Chk, Num)) {
            return false;
        }
        if (Parity(R.V[0]) == (P[31] >> 7)) {
            Sub(R.V[0], Gf0, R.V[0]);
        }
        Mul(R.V[3], R.V[0], R.V[1]);
        return true;
    }

    std::array<std::uint8_t, 64> Sha512Of(const std::vector<std::uint8_t>& Bytes) {
        return Hash::Sha512(std::span<const std::uint8_t>(Bytes.data(), Bytes.size()));
    }

    /** The clamped secret scalar (first half) and the nonce prefix (second half) of SHA-512(seed). */
    std::array<std::uint8_t, 64> ExpandSeed(const Seed& Secret) {
        std::array<std::uint8_t, 64> D = Hash::Sha512(std::span<const std::uint8_t>(Secret.data(), Secret.size()));
        D[0] &= 248;
        D[31] &= 127;
        D[31] |= 64;
        return D;
    }
} // namespace

PublicKey DerivePublicKey(const Seed& Secret) {
    std::array<std::uint8_t, 64> D = ExpandSeed(Secret);
    Point P;
    ScalarBase(P, D.data());
    PublicKey Out{};
    PointPack(Out.data(), P);
    SecureMemory::Zero(D.data(), D.size());
    return Out;
}

Signature Sign(const Seed& Secret, const std::span<const std::uint8_t> Message) {
    std::array<std::uint8_t, 64> D = ExpandSeed(Secret);
    const PublicKey Pub = DerivePublicKey(Secret);

    // r = H(prefix || M) mod L
    std::vector<std::uint8_t> Buffer;
    Buffer.reserve(64 + Message.size());
    Buffer.insert(Buffer.end(), D.begin() + 32, D.end());
    Buffer.insert(Buffer.end(), Message.begin(), Message.end());
    std::array<std::uint8_t, 64> Rh = Sha512Of(Buffer);
    SecureMemory::Zero(Buffer.data(), Buffer.size());
    Reduce(Rh.data());

    Signature Sig{};
    Point P;
    ScalarBase(P, Rh.data());
    PointPack(Sig.data(), P);

    // k = H(R || A || M) mod L
    Buffer.clear();
    Buffer.insert(Buffer.end(), Sig.begin(), Sig.begin() + 32);
    Buffer.insert(Buffer.end(), Pub.begin(), Pub.end());
    Buffer.insert(Buffer.end(), Message.begin(), Message.end());
    std::array<std::uint8_t, 64> K = Sha512Of(Buffer);
    Reduce(K.data());

    // S = (r + k * a) mod L
    std::int64_t X[64] = {0};
    for (int I = 0; I < 32; ++I) {
        X[I] = Rh[static_cast<std::size_t>(I)];
    }
    for (int I = 0; I < 32; ++I) {
        for (int J = 0; J < 32; ++J) {
            X[I + J] += static_cast<std::int64_t>(K[static_cast<std::size_t>(I)]) * static_cast<std::int64_t>(D[static_cast<std::size_t>(J)]);
        }
    }
    ModL(Sig.data() + 32, X);

    SecureMemory::Zero(D.data(), D.size());
    SecureMemory::Zero(Rh.data(), Rh.size());
    SecureMemory::Zero(X, sizeof(X));
    return Sig;
}

bool Verify(const PublicKey& Key, const std::span<const std::uint8_t> Message, const Signature& Sig) {
    // Reject S >= L (malleability): compare little-endian from the top byte.
    for (int I = 31; I >= 0; --I) {
        const std::int64_t Byte = Sig[static_cast<std::size_t>(32 + I)];
        if (Byte < OrderL[I]) {
            break;
        }
        if (Byte > OrderL[I] || I == 0) {
            return false;
        }
    }
    Point Q;
    if (!UnpackNeg(Q, Key.data())) {
        return false;
    }
    std::vector<std::uint8_t> Buffer;
    Buffer.reserve(64 + Message.size());
    Buffer.insert(Buffer.end(), Sig.begin(), Sig.begin() + 32);
    Buffer.insert(Buffer.end(), Key.begin(), Key.end());
    Buffer.insert(Buffer.end(), Message.begin(), Message.end());
    std::array<std::uint8_t, 64> H = Sha512Of(Buffer);
    Reduce(H.data());

    // R' = k * (-A) + S * B must equal R.
    Point P;
    ScalarMult(P, Q, H.data());
    Point SB;
    ScalarBase(SB, Sig.data() + 32);
    PointAdd(P, SB);
    std::uint8_t Check[32];
    PointPack(Check, P);
    return !Differ32(Sig.data(), Check);
}

} // namespace unsignedhx::Ed25519
