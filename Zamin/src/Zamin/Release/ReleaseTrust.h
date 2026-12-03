#pragma once

// The trust store of an install root (docs/Release.md#key-rotation-and-revocation): which release keys a package, an
// update feed or a statement may be signed with. It lives in <root>/trusted-keys/:
//
//   <id>.pub                    a trusted public key (the first one comes with `install --trust`)
//   rotations/<new id>.json     every accepted key rotation statement (kept as the evidence for its <new id>.pub)
//   revocations/<serial>.json   every accepted revocation list
//
// A key rotation statement introduces a new key and is signed by an old, trusted key: the old key vouches for the new
// one, so installers that trust the old key learn the new key from a file anyone may pass along (an update feed carries
// them). A revocation list names keys that are no longer trusted; it is signed by a trusted key that it does not itself
// revoke earlier (a key may revoke itself). Lists are numbered (Serial): an older or equal serial is not accepted
// again, and a revoked key stays revoked - later lists can only add to the set. Nothing signed by a revoked key is
// accepted any more: packages (install, update, rollback, verify-installed), feeds, rotation statements.
//
// Statement file: {"Statement": {...}, "Signatures": [{"Key": "<id>", "Ed25519": "<hex>"}]}; the signature covers the
// context line "zamin-release:<type>:1\n" followed by the statement's canonical JSON (keys sorted, no spaces).

#include "Zamin/Release/ReleaseManifest.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace Zamin::Release {

    struct KeyPair;

    // The bytes a statement / feed signature covers: "zamin-release:<context>:1\n" + text (a signature made for one
    // kind of file can never be passed off as another kind).
    std::string SigningMessage(std::string_view context, std::string_view text);

    struct KeyRotation
    {
        std::string OldKeyId, NewKeyId;
        std::string NewPublicKey;   // raw 32 bytes
        std::string Issued, Reason;
    };

    struct RevokedKey
    {
        std::string KeyId, Reason, Revoked;
    };
    struct RevocationList
    {
        int Serial = 0;
        std::string Issued;
        std::vector<RevokedKey> Keys;
    };

    // Writes a rotation statement: `newPublicKeyFile` introduced by the old key `oldSecretKeyFile`.
    bool MakeKeyRotation(const std::filesystem::path& oldSecretKeyFile, const std::filesystem::path& newPublicKeyFile, const std::string& reason,
                         const std::filesystem::path& out, std::string& error);
    // Writes a revocation list signed by `signingKeyFile`.
    bool MakeRevocationList(const std::filesystem::path& signingKeyFile, const RevocationList& list, const std::filesystem::path& out, std::string& error);

    struct TrustStore
    {
        std::filesystem::path Folder;                  // <root>/trusted-keys (empty: in memory only)
        std::vector<TrustedKey> Keys;                  // every *.pub, revoked ones included
        std::map<std::string, std::string> Revoked;    // key id -> reason
        int RevocationSerial = 0;
        std::vector<KeyRotation> Rotations;

        // The keys that may sign: Keys without the revoked ones.
        std::vector<TrustedKey> Active() const;
        bool IsActive(const std::string& keyId) const;
        const TrustedKey* Find(const std::string& keyId) const;
        // VerifyOptions with the revoked keys filled in.
        VerifyOptions MakeVerifyOptions(VerifyOptions options = {}) const;
    };

    // Reads a trust folder (its *.pub files, rotations/ and revocations/). A folder that does not exist is an empty store.
    TrustStore LoadTrustStore(const std::filesystem::path& folder);

    // Checks a statement file's JSON and its signature by an active key of the store; on success `statement` is its body
    // and `signer` the key id that signed it.
    bool VerifyStatement(const nlohmann::json& file, std::string_view type, const TrustStore& store, nlohmann::json& statement, std::string& signer,
                         std::string& error);

    // Applies a rotation statement: verified against the store, then (with `persist` and a Folder) the new key is written
    // as <id>.pub and the statement kept in rotations/. A statement already applied is fine (no change).
    // Refused: not signed by an active key, a signature that does not match, a new key that is revoked or whose id does
    // not match its key.
    bool ApplyKeyRotation(TrustStore& store, const nlohmann::json& file, bool persist, std::string& message);
    // Applies a revocation list (refused: an older serial, not signed by an active key, a damaged signature).
    bool ApplyRevocationList(TrustStore& store, const nlohmann::json& file, bool persist, std::string& message);

    bool ReadJsonFile(const std::filesystem::path& file, nlohmann::json& out, std::string& error);

}
