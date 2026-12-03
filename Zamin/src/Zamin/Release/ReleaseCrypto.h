#pragma once

// The release tooling's cryptography (docs/Release.md): SHA-256 of files and Ed25519 detached signatures, both from
// libsodium. Part of the ZaminReleaseKit static library (zamin-release, the editor's crash reports window, the tests);
// it does not depend on libZamin.so, so the updater keeps working whatever version of the engine is installed.

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace Zamin::Release {

    // sodium_init once; false when libsodium cannot be used (every function below then fails).
    bool InitCrypto();

    // SHA-256 as 64 lowercase hex digits.
    std::string Sha256Hex(std::string_view data);
    // A file's SHA-256 (streamed, any size) and its size. False with `error` when it cannot be read.
    bool Sha256File(const std::filesystem::path& file, std::string& hex, uint64_t* size = nullptr, std::string* error = nullptr);

    // An Ed25519 key pair: raw libsodium keys (32-byte public, 64-byte secret) and the key id - the first 16 hex digits
    // of the public key's SHA-256, written next to every signature so a verifier picks the right trusted key.
    struct KeyPair
    {
        std::string PublicKey;
        std::string SecretKey;
        std::string KeyId;
    };
    KeyPair GenerateKeyPair();
    std::string MakeKeyId(std::string_view publicKey);

    // Key files: "<base>.pub" ("zamin-release-public-key 1", "id <keyid>", "ed25519 <hex>") and "<base>.key" (the same
    // with the secret key, written with mode 0600 and never overwritten). Neither is ever part of a package.
    bool WriteKeyFiles(const std::filesystem::path& base, const KeyPair& keys, std::string& error);
    bool ReadPublicKey(const std::filesystem::path& file, std::string& publicKey, std::string& keyId, std::string& error);
    bool ReadSecretKey(const std::filesystem::path& file, KeyPair& keys, std::string& error);
    // A "<id>.pub" file for a raw public key (a key a rotation statement introduces, docs/Release.md#key-rotation-and-revocation).
    bool WritePublicKeyFile(const std::filesystem::path& file, std::string_view publicKey, std::string& error);

    // Ed25519 detached signatures (64 bytes).
    std::string SignDetached(std::string_view message, const KeyPair& keys);
    bool VerifyDetached(std::string_view message, std::string_view signature, std::string_view publicKey);

    // The text of a detached signature file (release-manifest.sig, feed.json.sig): "zamin-release-signature 1",
    // "key <id>", "ed25519 <hex>" - of `message` signed as it is (no context prefix is added here).
    std::string MakeSignatureText(std::string_view message, const KeyPair& keys);
    // Reads such a text; false when it is damaged.
    bool ParseSignatureText(std::string_view text, std::string& keyId, std::string& signature);

    std::string ToHex(std::string_view bytes);
    bool FromHex(std::string_view hex, std::string& bytes);

}
