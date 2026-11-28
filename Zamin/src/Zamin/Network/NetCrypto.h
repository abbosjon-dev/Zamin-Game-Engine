#pragma once

/// @file
/// @brief The network layer's cryptography (docs/Networking.md, "Security"): thin wrappers over libsodium - no
/// primitive of our own. X25519 key agreement, ChaCha20-Poly1305 (IETF) authenticated encryption, BLAKE2b hashing
/// and key derivation, HMAC-SHA-256, constant-time comparison, the system's random numbers; a sliding replay window
/// for packet counters; server identity key files. The transport (NetTransport.h) builds its handshake and packet
/// protection from these.

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

namespace Zamin::Net::Crypto {

    constexpr size_t KeySize = 32;   ///< X25519 keys, symmetric keys, hashes, MACs
    constexpr size_t TagSize = 16;   ///< the Poly1305 tag every sealed message carries
    using Key = std::array<uint8_t, KeySize>;

    /// libsodium is ready (sodium_init, once). False only when the library cannot run (no random source).
    bool Init();
    void Random(void* out, size_t size);
    uint64_t RandomU64();
    Key RandomKey();
    bool IsZero(const Key& key);
    /// 64 lowercase hex digits; FromHex takes upper or lower case (and ignores surrounding blanks), false otherwise.
    std::string ToHex(const Key& key);
    bool FromHex(std::string_view text, Key& out);
    /// The first 8 bytes in hex, grouped ("a1b2c3d4-e5f60718"): enough to recognise a key, not to pin it.
    std::string Fingerprint(const Key& publicKey);

    /// An X25519 key pair.
    struct KeyPair
    {
        Key Public{}, Secret{};
        static KeyPair Generate();
        /// The pair of a secret key (a server's identity file).
        static KeyPair FromSecret(const Key& secret);
    };
    /// X25519: the shared secret of our secret key and the peer's public key. False for a public key of low order
    /// (the result would be all zero - a peer forcing a known secret).
    bool Agree(const Key& secret, const Key& peerPublic, Key& shared);

    /// BLAKE2b-256 of the parts in order.
    Key Hash(std::initializer_list<std::span<const uint8_t>> parts);
    /// A key for one purpose: BLAKE2b-256 keyed with `key` over the label and the context.
    Key Derive(const Key& key, std::string_view label, std::span<const uint8_t> context = {});
    /// HMAC-SHA-256.
    Key Mac(const Key& key, std::span<const uint8_t> message);
    /// Constant time.
    bool Equal(const uint8_t* a, const uint8_t* b, size_t size);
    inline bool Equal(const Key& a, const Key& b) { return Equal(a.data(), b.data(), KeySize); }

    /// ChaCha20-Poly1305 (IETF): `out` gets size + TagSize bytes (the ciphertext, then the tag). The 96-bit nonce is
    /// the 32-bit `direction` and the 64-bit `counter`: a key must never seal two messages with the same pair.
    /// `out` may be `plain`.
    void Seal(const Key& key, uint32_t direction, uint64_t counter, std::span<const uint8_t> aad, const uint8_t* plain, size_t size, uint8_t* out);
    /// The other way: `sealedSize` includes the tag; `out` gets sealedSize - TagSize bytes. False (and `out` left
    /// undefined) when the tag does not match - another key, a changed byte, another nonce or another aad.
    bool Open(const Key& key, uint32_t direction, uint64_t counter, std::span<const uint8_t> aad, const uint8_t* sealed, size_t sealedSize, uint8_t* out);

    /// A server's identity: its X25519 secret key in a file (64 hex digits). Load reads it; LoadOrCreate makes a new
    /// one when there is no file (the folder is created, the file is readable by its owner only). False with a
    /// reason otherwise.
    bool LoadSecretKey(const std::filesystem::path& file, Key& secret, std::string* error = nullptr);
    bool LoadOrCreateSecretKey(const std::filesystem::path& file, Key& secret, bool* created = nullptr, std::string* error = nullptr);

}

namespace Zamin::Net {

    /// Which packet counters were seen: the highest, and a window of the Size before it. A counter older than the
    /// window, or one seen already, is a replay (or a duplicate); within the window packets may arrive in any order.
    class ReplayWindow
    {
    public:
        static constexpr uint64_t Size = 1024;
        /// The counter is new (call it before decrypting: cheap).
        bool Fresh(uint64_t counter) const;
        /// Records it (only after the packet's tag checked out).
        void Accept(uint64_t counter);
        uint64_t Highest() const { return m_Highest; }

    private:
        uint64_t m_Highest = 0;
        bool m_Any = false;
        std::array<uint64_t, Size / 64> m_Bits{};
    };

}
