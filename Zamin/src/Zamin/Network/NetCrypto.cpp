#include "Zamin/Network/NetCrypto.h"

#include <sodium.h>

#include <cctype>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Zamin::Net::Crypto {

    static_assert(KeySize == crypto_scalarmult_curve25519_BYTES && KeySize == crypto_aead_chacha20poly1305_ietf_KEYBYTES);
    static_assert(TagSize == crypto_aead_chacha20poly1305_ietf_ABYTES && crypto_aead_chacha20poly1305_ietf_NPUBBYTES == 12);
    static_assert(KeySize == crypto_auth_hmacsha256_BYTES);

    bool Init()
    {
        static const bool ready = sodium_init() >= 0;
        return ready;
    }

    void Random(void* out, size_t size)
    {
        Init();
        randombytes_buf(out, size);
    }

    uint64_t RandomU64()
    {
        uint64_t v = 0;
        Random(&v, sizeof(v));
        return v;
    }

    Key RandomKey()
    {
        Key k;
        Random(k.data(), k.size());
        return k;
    }

    bool IsZero(const Key& key) { return sodium_is_zero(key.data(), key.size()) == 1; }

    std::string ToHex(const Key& key)
    {
        char text[KeySize * 2 + 1];
        sodium_bin2hex(text, sizeof(text), key.data(), key.size());
        return text;
    }

    bool FromHex(std::string_view text, Key& out)
    {
        while (!text.empty() && std::isspace((unsigned char)text.front())) text.remove_prefix(1);
        while (!text.empty() && std::isspace((unsigned char)text.back())) text.remove_suffix(1);
        if (text.size() != KeySize * 2) return false;
        Key k;
        size_t length = 0;
        const char* end = nullptr;
        if (sodium_hex2bin(k.data(), k.size(), text.data(), text.size(), nullptr, &length, &end) != 0 || length != KeySize || end != text.data() + text.size())
            return false;
        out = k;
        return true;
    }

    std::string Fingerprint(const Key& publicKey)
    {
        const std::string hex = ToHex(publicKey);
        return hex.substr(0, 8) + "-" + hex.substr(8, 8);
    }

    KeyPair KeyPair::Generate()
    {
        Init();
        KeyPair pair;
        crypto_box_keypair(pair.Public.data(), pair.Secret.data()); // an X25519 pair
        return pair;
    }

    KeyPair KeyPair::FromSecret(const Key& secret)
    {
        Init();
        KeyPair pair;
        pair.Secret = secret;
        crypto_scalarmult_curve25519_base(pair.Public.data(), secret.data());
        return pair;
    }

    bool Agree(const Key& secret, const Key& peerPublic, Key& shared)
    {
        Init();
        return crypto_scalarmult_curve25519(shared.data(), secret.data(), peerPublic.data()) == 0;
    }

    Key Hash(std::initializer_list<std::span<const uint8_t>> parts)
    {
        Init();
        crypto_generichash_state state;
        crypto_generichash_init(&state, nullptr, 0, KeySize);
        for (auto part : parts) crypto_generichash_update(&state, part.data(), part.size());
        Key out;
        crypto_generichash_final(&state, out.data(), out.size());
        return out;
    }

    Key Derive(const Key& key, std::string_view label, std::span<const uint8_t> context)
    {
        Init();
        crypto_generichash_state state;
        crypto_generichash_init(&state, key.data(), key.size(), KeySize);
        const uint8_t length = uint8_t(label.size());
        crypto_generichash_update(&state, &length, 1); // the label's length first: no label is a prefix of another
        crypto_generichash_update(&state, reinterpret_cast<const uint8_t*>(label.data()), label.size());
        crypto_generichash_update(&state, context.data(), context.size());
        Key out;
        crypto_generichash_final(&state, out.data(), out.size());
        return out;
    }

    Key Mac(const Key& key, std::span<const uint8_t> message)
    {
        Init();
        Key out;
        crypto_auth_hmacsha256_state state;
        crypto_auth_hmacsha256_init(&state, key.data(), key.size());
        crypto_auth_hmacsha256_update(&state, message.data(), message.size());
        crypto_auth_hmacsha256_final(&state, out.data());
        return out;
    }

    bool Equal(const uint8_t* a, const uint8_t* b, size_t size) { return sodium_memcmp(a, b, size) == 0; }

    namespace {
        void Nonce(uint32_t direction, uint64_t counter, uint8_t (&nonce)[12])
        {
            for (int i = 0; i < 4; ++i) nonce[i] = uint8_t(direction >> (8 * i));
            for (int i = 0; i < 8; ++i) nonce[4 + i] = uint8_t(counter >> (8 * i));
        }
    }

    void Seal(const Key& key, uint32_t direction, uint64_t counter, std::span<const uint8_t> aad, const uint8_t* plain, size_t size, uint8_t* out)
    {
        uint8_t nonce[12];
        Nonce(direction, counter, nonce);
        unsigned long long written = 0;
        crypto_aead_chacha20poly1305_ietf_encrypt(out, &written, plain, size, aad.data(), aad.size(), nullptr, nonce, key.data());
    }

    bool Open(const Key& key, uint32_t direction, uint64_t counter, std::span<const uint8_t> aad, const uint8_t* sealed, size_t sealedSize, uint8_t* out)
    {
        if (sealedSize < TagSize) return false;
        uint8_t nonce[12];
        Nonce(direction, counter, nonce);
        unsigned long long written = 0;
        return crypto_aead_chacha20poly1305_ietf_decrypt(out, &written, nullptr, sealed, sealedSize, aad.data(), aad.size(), nonce, key.data()) == 0;
    }

    bool LoadSecretKey(const std::filesystem::path& file, Key& secret, std::string* error)
    {
        std::ifstream in(file);
        if (!in)
        {
            if (error) *error = "cannot read " + file.string();
            return false;
        }
        std::stringstream text;
        text << in.rdbuf();
        Key k;
        if (!FromHex(text.str(), k) || IsZero(k))
        {
            if (error) *error = file.string() + ": not a server key (64 hex digits)";
            return false;
        }
        secret = k;
        return true;
    }

    bool LoadOrCreateSecretKey(const std::filesystem::path& file, Key& secret, bool* created, std::string* error)
    {
        if (created) *created = false;
        std::error_code ec;
        if (std::filesystem::exists(file, ec)) return LoadSecretKey(file, secret, error);
        if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
        const KeyPair pair = KeyPair::Generate();
        const std::string text = ToHex(pair.Secret) + "\n";
        // Readable by its owner only; O_EXCL: two servers starting at once do not overwrite each other's key.
        const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0)
        {
            if (errno == EEXIST) return LoadSecretKey(file, secret, error);
            if (error) *error = "cannot write " + file.string() + ": " + std::strerror(errno);
            return false;
        }
        const bool written = ::write(fd, text.data(), text.size()) == ssize_t(text.size());
        ::close(fd);
        if (!written)
        {
            std::filesystem::remove(file, ec);
            if (error) *error = "cannot write " + file.string();
            return false;
        }
        secret = pair.Secret;
        if (created) *created = true;
        return true;
    }

}

namespace Zamin::Net {

    bool ReplayWindow::Fresh(uint64_t counter) const
    {
        if (!m_Any || counter > m_Highest) return true;
        if (m_Highest - counter >= Size) return false; // older than the window
        return (m_Bits[(counter % Size) / 64] & (1ull << (counter % 64))) == 0;
    }

    void ReplayWindow::Accept(uint64_t counter)
    {
        if (!m_Any || counter > m_Highest)
        {
            if (!m_Any || counter - m_Highest >= Size) m_Bits.fill(0);
            else
                for (uint64_t c = m_Highest + 1; c < counter; ++c) m_Bits[(c % Size) / 64] &= ~(1ull << (c % 64)); // skipped: not seen yet
            m_Highest = counter;
            m_Any = true;
        }
        else if (m_Highest - counter >= Size)
            return;
        m_Bits[(counter % Size) / 64] |= 1ull << (counter % 64);
    }

}
