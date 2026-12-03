#include "Zamin/Release/ReleaseCrypto.h"

#include <sodium.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <sstream>
#include <vector>

namespace Zamin::Release {

    namespace fs = std::filesystem;

    bool InitCrypto()
    {
        static const bool ready = sodium_init() >= 0;
        return ready;
    }

    std::string ToHex(std::string_view bytes)
    {
        std::string out(bytes.size() * 2 + 1, '\0');
        sodium_bin2hex(out.data(), out.size(), reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
        out.pop_back();
        return out;
    }

    bool FromHex(std::string_view hex, std::string& bytes)
    {
        if (hex.size() % 2 != 0)
            return false;
        bytes.assign(hex.size() / 2, '\0');
        size_t length = 0;
        const char* end = nullptr;
        if (sodium_hex2bin(reinterpret_cast<unsigned char*>(bytes.data()), bytes.size(), hex.data(), hex.size(), nullptr, &length, &end) != 0 ||
            length != bytes.size() || end != hex.data() + hex.size())
            return false;
        return true;
    }

    std::string Sha256Hex(std::string_view data)
    {
        InitCrypto();
        unsigned char digest[crypto_hash_sha256_BYTES];
        crypto_hash_sha256(digest, reinterpret_cast<const unsigned char*>(data.data()), data.size());
        return ToHex({ reinterpret_cast<const char*>(digest), sizeof(digest) });
    }

    bool Sha256File(const fs::path& file, std::string& hex, uint64_t* size, std::string* error)
    {
        InitCrypto();
        std::ifstream in(file, std::ios::binary);
        if (!in)
        {
            if (error)
                *error = "cannot read " + file.string();
            return false;
        }
        crypto_hash_sha256_state state;
        crypto_hash_sha256_init(&state);
        std::vector<char> buffer(1 << 20);
        uint64_t total = 0;
        while (in)
        {
            in.read(buffer.data(), (std::streamsize)buffer.size());
            const std::streamsize got = in.gcount();
            if (got <= 0)
                break;
            crypto_hash_sha256_update(&state, reinterpret_cast<const unsigned char*>(buffer.data()), (unsigned long long)got);
            total += (uint64_t)got;
        }
        if (in.bad())
        {
            if (error)
                *error = "read error in " + file.string();
            return false;
        }
        unsigned char digest[crypto_hash_sha256_BYTES];
        crypto_hash_sha256_final(&state, digest);
        hex = ToHex({ reinterpret_cast<const char*>(digest), sizeof(digest) });
        if (size)
            *size = total;
        return true;
    }

    std::string MakeKeyId(std::string_view publicKey) { return Sha256Hex(publicKey).substr(0, 16); }

    KeyPair GenerateKeyPair()
    {
        InitCrypto();
        KeyPair keys;
        keys.PublicKey.assign(crypto_sign_PUBLICKEYBYTES, '\0');
        keys.SecretKey.assign(crypto_sign_SECRETKEYBYTES, '\0');
        crypto_sign_keypair(reinterpret_cast<unsigned char*>(keys.PublicKey.data()), reinterpret_cast<unsigned char*>(keys.SecretKey.data()));
        keys.KeyId = MakeKeyId(keys.PublicKey);
        return keys;
    }

    namespace {
        // "<magic>\nid <keyid>\ned25519 <hex>\n" -> the key bytes and id.
        bool ParseKeyFile(const fs::path& file, std::string_view magic, size_t keyBytes, std::string& key, std::string& keyId, std::string& error)
        {
            std::ifstream in(file);
            if (!in)
            {
                error = "cannot read the key file " + file.string();
                return false;
            }
            std::string line, hex;
            bool header = false;
            keyId.clear();
            while (std::getline(in, line))
            {
                if (line == magic)
                    header = true;
                else if (line.starts_with("id "))
                    keyId = line.substr(3);
                else if (line.starts_with("ed25519 "))
                    hex = line.substr(8);
            }
            if (!header || hex.empty() || !FromHex(hex, key) || key.size() != keyBytes)
            {
                error = "not a " + std::string(magic) + " file: " + file.string();
                return false;
            }
            return true;
        }
    }

    bool WriteKeyFiles(const fs::path& base, const KeyPair& keys, std::string& error)
    {
        const fs::path secret = fs::path(base.string() + ".key");
        const fs::path pub = fs::path(base.string() + ".pub");
        std::error_code ec;
        if (fs::exists(secret, ec) || fs::exists(pub, ec))
        {
            error = "refusing to overwrite an existing key: " + secret.string();
            return false;
        }
        if (!base.parent_path().empty())
            fs::create_directories(base.parent_path(), ec);
        // The secret key: created 0600 from the start (never readable by others, not even for a moment).
        const int fd = ::open(secret.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0)
        {
            error = "cannot create " + secret.string();
            return false;
        }
        const std::string secretText = "zamin-release-secret-key 1\nid " + keys.KeyId + "\ned25519 " + ToHex(keys.SecretKey) + "\n";
        const bool written = ::write(fd, secretText.data(), secretText.size()) == (ssize_t)secretText.size();
        ::close(fd);
        std::ofstream out(pub);
        out << "zamin-release-public-key 1\nid " << keys.KeyId << "\ned25519 " << ToHex(keys.PublicKey) << "\n";
        if (!written || !out)
        {
            error = "cannot write the key files " + base.string();
            return false;
        }
        return true;
    }

    bool ReadPublicKey(const fs::path& file, std::string& publicKey, std::string& keyId, std::string& error)
    {
        if (!ParseKeyFile(file, "zamin-release-public-key 1", crypto_sign_PUBLICKEYBYTES, publicKey, keyId, error))
            return false;
        if (keyId != MakeKeyId(publicKey))
        {
            error = "the key id does not match the key in " + file.string();
            return false;
        }
        return true;
    }

    bool ReadSecretKey(const fs::path& file, KeyPair& keys, std::string& error)
    {
        InitCrypto();
        if (!ParseKeyFile(file, "zamin-release-secret-key 1", crypto_sign_SECRETKEYBYTES, keys.SecretKey, keys.KeyId, error))
            return false;
        keys.PublicKey.assign(crypto_sign_PUBLICKEYBYTES, '\0');
        crypto_sign_ed25519_sk_to_pk(reinterpret_cast<unsigned char*>(keys.PublicKey.data()), reinterpret_cast<const unsigned char*>(keys.SecretKey.data()));
        if (keys.KeyId != MakeKeyId(keys.PublicKey))
        {
            error = "the key id does not match the key in " + file.string();
            return false;
        }
        return true;
    }

    bool WritePublicKeyFile(const fs::path& file, std::string_view publicKey, std::string& error)
    {
        if (publicKey.size() != crypto_sign_PUBLICKEYBYTES)
        {
            error = "not an Ed25519 public key";
            return false;
        }
        std::error_code ec;
        if (!file.parent_path().empty())
            fs::create_directories(file.parent_path(), ec);
        std::ofstream out(file, std::ios::trunc);
        out << "zamin-release-public-key 1\nid " << MakeKeyId(publicKey) << "\ned25519 " << ToHex(publicKey) << "\n";
        if (!out)
        {
            error = "cannot write " + file.string();
            return false;
        }
        return true;
    }

    std::string MakeSignatureText(std::string_view message, const KeyPair& keys)
    {
        return "zamin-release-signature 1\nkey " + keys.KeyId + "\ned25519 " + ToHex(SignDetached(message, keys)) + "\n";
    }

    bool ParseSignatureText(std::string_view text, std::string& keyId, std::string& signature)
    {
        std::istringstream in{ std::string(text) };
        std::string line, hex;
        bool header = false;
        keyId.clear();
        while (std::getline(in, line))
        {
            if (line == "zamin-release-signature 1")
                header = true;
            else if (line.starts_with("key "))
                keyId = line.substr(4);
            else if (line.starts_with("ed25519 "))
                hex = line.substr(8);
        }
        return header && FromHex(hex, signature) && signature.size() == crypto_sign_BYTES;
    }

    std::string SignDetached(std::string_view message, const KeyPair& keys)
    {
        InitCrypto();
        std::string signature(crypto_sign_BYTES, '\0');
        crypto_sign_detached(reinterpret_cast<unsigned char*>(signature.data()), nullptr, reinterpret_cast<const unsigned char*>(message.data()),
                             message.size(), reinterpret_cast<const unsigned char*>(keys.SecretKey.data()));
        return signature;
    }

    bool VerifyDetached(std::string_view message, std::string_view signature, std::string_view publicKey)
    {
        if (!InitCrypto() || signature.size() != crypto_sign_BYTES || publicKey.size() != crypto_sign_PUBLICKEYBYTES)
            return false;
        return crypto_sign_verify_detached(reinterpret_cast<const unsigned char*>(signature.data()), reinterpret_cast<const unsigned char*>(message.data()),
                                           message.size(), reinterpret_cast<const unsigned char*>(publicKey.data())) == 0;
    }

}
