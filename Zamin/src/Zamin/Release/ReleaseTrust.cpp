#include "Zamin/Release/ReleaseTrust.h"
#include "Zamin/Core/JsonParse.h"

#include "Zamin/Release/ReleaseCrypto.h"

#include <algorithm>
#include <ctime>
#include <fstream>
#include <sstream>

namespace Zamin::Release {

    namespace fs = std::filesystem;
    using json = nlohmann::json; // std::map: sorted keys, so dump() is canonical

    namespace {
        std::string Now()
        {
            const std::time_t t = std::time(nullptr);
            std::tm tm{};
            gmtime_r(&t, &tm);
            char text[32];
            std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &tm);
            return text;
        }

        bool WriteText(const fs::path& file, const std::string& text, std::string& error)
        {
            std::error_code ec;
            if (!file.parent_path().empty())
                fs::create_directories(file.parent_path(), ec);
            const fs::path temporary = file.string() + ".new";
            {
                std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
                out << text;
                if (!out)
                {
                    error = "cannot write " + file.string();
                    return false;
                }
            }
            fs::rename(temporary, file, ec);
            if (ec)
            {
                error = "cannot write " + file.string() + ": " + ec.message();
                return false;
            }
            return true;
        }

        json SignStatement(const json& statement, std::string_view type, const KeyPair& keys)
        {
            const std::string signature = SignDetached(SigningMessage(type, statement.dump()), keys);
            return json{ { "Statement", statement }, { "Signatures", json::array({ json{ { "Key", keys.KeyId }, { "Ed25519", ToHex(signature) } } }) } };
        }

        bool SafeKeyId(const std::string& id)
        {
            return id.size() == 16 && std::all_of(id.begin(), id.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
        }
    }

    std::string SigningMessage(std::string_view context, std::string_view text)
    {
        std::string message = "zamin-release:";
        message += context;
        message += ":1\n";
        message += text;
        return message;
    }

    bool ReadJsonFile(const fs::path& file, json& out, std::string& error)
    {
        std::ifstream in(file, std::ios::binary);
        if (!in)
        {
            error = "cannot read " + file.string();
            return false;
        }
        std::ostringstream text;
        text << in.rdbuf();
        out = ParseJson<json>(text.str(), false);
        if (out.is_discarded())
        {
            error = file.string() + " is not valid JSON";
            return false;
        }
        return true;
    }

    bool MakeKeyRotation(const fs::path& oldSecretKeyFile, const fs::path& newPublicKeyFile, const std::string& reason, const fs::path& out, std::string& error)
    {
        KeyPair old;
        if (!ReadSecretKey(oldSecretKeyFile, old, error))
            return false;
        std::string newKey, newId;
        if (!ReadPublicKey(newPublicKeyFile, newKey, newId, error))
            return false;
        if (newId == old.KeyId)
        {
            error = "the new key is the old key";
            return false;
        }
        const json statement = { { "Type", "key-rotation" }, { "Format", 1 },    { "OldKey", old.KeyId }, { "NewKey", newId },
                                 { "NewPublicKey", ToHex(newKey) }, { "Issued", Now() }, { "Reason", reason } };
        return WriteText(out, SignStatement(statement, "key-rotation", old).dump(2) + "\n", error);
    }

    bool MakeRevocationList(const fs::path& signingKeyFile, const RevocationList& list, const fs::path& out, std::string& error)
    {
        KeyPair keys;
        if (!ReadSecretKey(signingKeyFile, keys, error))
            return false;
        if (list.Serial < 1)
        {
            error = "a revocation list needs a serial number of 1 or more";
            return false;
        }
        json revoked = json::array();
        for (const RevokedKey& k : list.Keys)
        {
            if (!SafeKeyId(k.KeyId))
            {
                error = "not a key id: " + k.KeyId;
                return false;
            }
            revoked.push_back({ { "Key", k.KeyId }, { "Reason", k.Reason }, { "Revoked", k.Revoked.empty() ? Now() : k.Revoked } });
        }
        const json statement = { { "Type", "key-revocation-list" }, { "Format", 1 }, { "Serial", list.Serial },
                                 { "Issued", list.Issued.empty() ? Now() : list.Issued }, { "Revoked", revoked } };
        return WriteText(out, SignStatement(statement, "key-revocation-list", keys).dump(2) + "\n", error);
    }

    std::vector<TrustedKey> TrustStore::Active() const
    {
        std::vector<TrustedKey> keys;
        for (const TrustedKey& k : Keys)
            if (!Revoked.contains(k.KeyId))
                keys.push_back(k);
        return keys;
    }

    bool TrustStore::IsActive(const std::string& keyId) const { return Find(keyId) && !Revoked.contains(keyId); }

    const TrustedKey* TrustStore::Find(const std::string& keyId) const
    {
        for (const TrustedKey& k : Keys)
            if (k.KeyId == keyId)
                return &k;
        return nullptr;
    }

    VerifyOptions TrustStore::MakeVerifyOptions(VerifyOptions options) const
    {
        options.Revoked = Revoked;
        return options;
    }

    bool VerifyStatement(const json& file, std::string_view type, const TrustStore& store, json& statement, std::string& signer, std::string& error)
    {
        if (!file.is_object() || !file.contains("Statement") || !file["Statement"].is_object() || !file.contains("Signatures") ||
            !file["Signatures"].is_array())
        {
            error = "not a signed statement";
            return false;
        }
        statement = file["Statement"];
        if (statement.value("Type", "") != type || statement.value("Format", 0) != 1)
        {
            error = "not a " + std::string(type) + " statement (format 1)";
            return false;
        }
        const std::string message = SigningMessage(type, statement.dump());
        std::string lastProblem = "it has no signature";
        for (const json& s : file["Signatures"])
        {
            const std::string keyId = s.is_object() ? s.value("Key", "") : "";
            std::string signature;
            if (!s.is_object() || !FromHex(s.value("Ed25519", ""), signature))
            {
                lastProblem = "a damaged signature";
                continue;
            }
            if (store.Revoked.contains(keyId))
            {
                lastProblem = "signed by the revoked key " + keyId;
                continue;
            }
            const TrustedKey* key = store.Find(keyId);
            if (!key)
            {
                lastProblem = "signed by a key that is not trusted (" + keyId + ")";
                continue;
            }
            if (!VerifyDetached(message, signature, key->PublicKey))
            {
                lastProblem = "the signature of key " + keyId + " does not match the statement (forged or changed)";
                continue;
            }
            signer = keyId;
            return true;
        }
        error = lastProblem;
        return false;
    }

    TrustStore LoadTrustStore(const fs::path& folder)
    {
        TrustStore store;
        store.Folder = folder;
        store.Keys = LoadTrustedKeys(folder);
        std::error_code ec;
        // Revocation lists: their union (each one was verified when it was accepted; re-checked here against the keys it
        // was signed with, so a list dropped into the folder by hand is not taken on trust).
        std::vector<std::pair<int, json>> lists;
        for (const auto& e : fs::directory_iterator(folder / "revocations", ec))
        {
            json file;
            std::string error;
            if (e.path().extension() == ".json" && ReadJsonFile(e.path(), file, error) && file.contains("Statement") && file["Statement"].is_object())
                lists.emplace_back(file["Statement"].value("Serial", 0), std::move(file));
        }
        std::sort(lists.begin(), lists.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [serial, file] : lists)
        {
            json statement;
            std::string signer, error;
            // Keys are checked with what is revoked so far (a later list cannot be signed by a key an earlier one revoked).
            if (!VerifyStatement(file, "key-revocation-list", store, statement, signer, error))
                continue;
            for (const json& k : statement.value("Revoked", json::array()))
                if (k.is_object())
                    store.Revoked.emplace(k.value("Key", ""), k.value("Reason", ""));
            store.RevocationSerial = std::max(store.RevocationSerial, serial);
        }
        for (const auto& e : fs::directory_iterator(folder / "rotations", ec))
        {
            json file;
            std::string error;
            if (e.path().extension() != ".json" || !ReadJsonFile(e.path(), file, error) || !file.contains("Statement"))
                continue;
            const json& s = file["Statement"];
            if (!s.is_object())
                continue;
            KeyRotation r;
            r.OldKeyId = s.value("OldKey", "");
            r.NewKeyId = s.value("NewKey", "");
            r.Issued = s.value("Issued", "");
            r.Reason = s.value("Reason", "");
            store.Rotations.push_back(std::move(r));
        }
        std::sort(store.Rotations.begin(), store.Rotations.end(), [](const KeyRotation& a, const KeyRotation& b) { return a.Issued < b.Issued; });
        return store;
    }

    bool ApplyKeyRotation(TrustStore& store, const json& file, bool persist, std::string& message)
    try
    {
        json statement;
        std::string signer, error;
        if (!VerifyStatement(file, "key-rotation", store, statement, signer, error))
        {
            message = "key rotation refused: " + error;
            return false;
        }
        KeyRotation r;
        r.OldKeyId = statement.value("OldKey", "");
        r.NewKeyId = statement.value("NewKey", "");
        r.Issued = statement.value("Issued", "");
        r.Reason = statement.value("Reason", "");
        if (r.OldKeyId != signer)
        {
            message = "key rotation refused: it names the old key " + r.OldKeyId + " but is signed by " + signer;
            return false;
        }
        if (!FromHex(statement.value("NewPublicKey", ""), r.NewPublicKey) || r.NewPublicKey.size() != 32 || MakeKeyId(r.NewPublicKey) != r.NewKeyId)
        {
            message = "key rotation refused: the new key's id does not match the key";
            return false;
        }
        if (store.Revoked.contains(r.NewKeyId))
        {
            message = "key rotation refused: the new key " + r.NewKeyId + " is revoked";
            return false;
        }
        if (store.Find(r.NewKeyId))
        {
            message = "key " + r.NewKeyId + " is already trusted";
            return true;
        }
        TrustedKey key;
        key.KeyId = r.NewKeyId;
        key.PublicKey = r.NewPublicKey;
        if (persist && !store.Folder.empty())
        {
            key.File = store.Folder / (r.NewKeyId + ".pub");
            if (!WriteText(store.Folder / "rotations" / (r.NewKeyId + ".json"), file.dump(2) + "\n", error) ||
                !WritePublicKeyFile(key.File, r.NewPublicKey, error))
            {
                message = "key rotation: " + error;
                return false;
            }
        }
        store.Keys.push_back(std::move(key));
        std::sort(store.Keys.begin(), store.Keys.end(), [](const TrustedKey& a, const TrustedKey& b) { return a.KeyId < b.KeyId; });
        store.Rotations.push_back(r);
        message = "trusted the new key " + r.NewKeyId + " (introduced by " + r.OldKeyId + (r.Reason.empty() ? "" : ": " + r.Reason) + ")";
        return true;
    }
    catch (const std::exception& e)
    {
        // (A statement of the right shape but wrong value types - a feed from anyone can carry one: FormatFuzzReleaseTrust.)
        message = std::string("key rotation refused: a damaged statement (") + e.what() + ")";
        return false;
    }

    bool ApplyRevocationList(TrustStore& store, const json& file, bool persist, std::string& message)
    try
    {
        json statement;
        std::string signer, error;
        if (!VerifyStatement(file, "key-revocation-list", store, statement, signer, error))
        {
            message = "revocation list refused: " + error;
            return false;
        }
        const int serial = statement.value("Serial", 0);
        if (serial <= store.RevocationSerial)
        {
            const bool same = serial == store.RevocationSerial;
            message = same ? "revocation list " + std::to_string(serial) + " is already applied"
                           : "revocation list refused: serial " + std::to_string(serial) + " is older than the one applied (" +
                                 std::to_string(store.RevocationSerial) + ")";
            return same;
        }
        std::vector<std::string> added;
        for (const json& k : statement.value("Revoked", json::array()))
        {
            const std::string id = k.is_object() ? k.value("Key", "") : "";
            if (!SafeKeyId(id))
            {
                message = "revocation list refused: a damaged entry";
                return false;
            }
            if (store.Revoked.emplace(id, k.value("Reason", "")).second)
                added.push_back(id);
        }
        if (persist && !store.Folder.empty() &&
            !WriteText(store.Folder / "revocations" / (std::to_string(serial) + ".json"), file.dump(2) + "\n", error))
        {
            message = "revocation list: " + error;
            return false;
        }
        store.RevocationSerial = serial;
        message = "revocation list " + std::to_string(serial) + " (signed by " + signer + "): ";
        if (added.empty())
            message += "no new keys revoked";
        for (size_t i = 0; i < added.size(); i++)
            message += (i ? ", " : "revoked ") + added[i];
        return true;
    }
    catch (const std::exception& e)
    {
        message = std::string("revocation list refused: a damaged statement (") + e.what() + ")";
        return false;
    }
}
