#include "Zamin/Network/NetGame.h"

#include "Zamin/Core/GameState.h"
#include "Zamin/Core/SaveData.h"
#include "Zamin/Core/Input.h"
#include "Zamin/Network/NetCodec.h"
#include "Zamin/Project/Project.h"
#include "Zamin/Scene/Components.h"
#include "Zamin/Scene/Scene.h"
#include "Zamin/Utils/FileSystem.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <fstream>
#include <sstream>

namespace Zamin::Net {

    SessionSettings SettingsFor(const ProjectConfig& config)
    {
        SessionSettings s;
        s.Transport.ProjectId = Hash64(config.Name);
        s.Transport.ProtocolVersion = uint16_t(1 + Hash64(config.Player.Version) % 65000);
        return s;
    }

    bool Launch(Session& session, Scene& scene, const SessionSettings& base, const LaunchOptions& options, std::string* error)
    {
        SessionSettings settings = base;
        settings.Host = options.Host;
        // ZAMIN_NET_STATE_LOG=N (tests): the NETSTATE lines every N ticks.
        if (const char* every = std::getenv("ZAMIN_NET_STATE_LOG")) settings.StateLogEvery = uint32_t(std::clamp(std::atoi(every), 0, 100000));
        // ZAMIN_NET_PRECISION=<metres> (measurements): the snapshot quantization's position step (0: 32-bit floats for
        // every transform part, as before quantization).
        if (const char* precision = std::getenv("ZAMIN_NET_PRECISION"))
        {
            const float step = float(std::atof(precision));
            settings.PositionPrecision = step;
            settings.ScalePrecision = step;
            if (step <= 0) settings.RotationPrecision = 0;
        }
        if (options.MaxClients) settings.Transport.MaxClients = options.MaxClients;
        if (options.TickRate) settings.TickRate = options.TickRate;
        ConditionerSettings conditioner;
        if (!options.Conditioner.empty() && !ConditionerSettings::Parse(options.Conditioner, conditioner, error)) return false;
        auto wrap = [&](std::unique_ptr<Socket> socket) -> std::unique_ptr<Socket> {
            // Always through a conditioner (off unless asked): the editor's Network panel turns it on later.
            return std::make_unique<LinkConditioner>(std::move(socket), conditioner);
        };
        std::string password = options.Password;
        if (!options.PasswordFile.empty())
        {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(options.PasswordFile, ec))
            {
                if (error) *error = "no password file " + options.PasswordFile.string();
                return false;
            }
            std::istringstream in(FileSystem::ReadTextFile(options.PasswordFile));
            std::getline(in, password);
            while (!password.empty() && (password.back() == '\r' || password.back() == ' ')) password.pop_back();
        }
        if (!password.empty()) settings.Transport.Password = password;
        if (options.Server)
        {
            if (!options.ServerIdentity.empty())
            {
                bool created = false;
                std::string reason;
                if (!Crypto::LoadOrCreateSecretKey(options.ServerIdentity, settings.Transport.ServerSecretKey, &created, &reason))
                {
                    if (error) *error = "server identity: " + reason;
                    return false;
                }
                const std::string pub = Crypto::ToHex(Crypto::KeyPair::FromSecret(settings.Transport.ServerSecretKey).Public);
                std::filesystem::path pubFile = options.ServerIdentity;
                pubFile.replace_extension(".pub");
                std::error_code ec;
                if (!std::filesystem::is_regular_file(pubFile, ec) || FileSystem::ReadTextFile(pubFile) != pub + "\n") FileSystem::WriteTextFile(pubFile, pub + "\n");
                ZM_CORE_INFO("[Network] Server identity {} ({}); clients pin it with --server-key {}", options.ServerIdentity.string(), created ? "new" : "loaded", pub);
            }
            auto socket = UdpSocket::Open(options.Port, false, error);
            if (!socket) return false;
            return session.StartServer(scene, wrap(std::move(socket)), settings, error);
        }
        Address server;
        if (!Address::Parse(options.Connect, server, error)) return false;
        auto socket = UdpSocket::Open(0, false, error);
        if (!socket) return false;
        if (!options.ServerKey.empty() && !ParseServerKey(options.ServerKey, settings.Transport.PinnedServerKey, error)) return false;
        uint32_t id = 0;
        Crypto::Key secret{};
        if (!options.SessionFile.empty() && LoadSessionFile(options.SessionFile, id, secret))
            ZM_CORE_INFO("[Network] Resuming session {} from {}", id, options.SessionFile.string());
        return session.StartClient(scene, wrap(std::move(socket)), server, settings, id, secret, error);
    }

    std::filesystem::path DefaultServerIdentity(const ProjectConfig& config) { return SaveData::GetDirectoryForProject(config.Name) / "server-identity.key"; }

    bool ParseServerKey(const std::string& text, Crypto::Key& key, std::string* error)
    {
        if (Crypto::FromHex(text, key) && !Crypto::IsZero(key)) return true;
        std::error_code ec;
        if (std::filesystem::is_regular_file(text, ec) && Crypto::FromHex(FileSystem::ReadTextFile(text), key) && !Crypto::IsZero(key)) return true;
        if (error) *error = "--server-key " + text + ": 64 hex digits (the server's public key) or a file that holds them are needed";
        return false;
    }

    bool LoadSessionFile(const std::filesystem::path& file, uint32_t& client, Crypto::Key& secret)
    {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(file, ec)) return false;
        std::istringstream in(FileSystem::ReadTextFile(file));
        uint64_t id = 0;
        std::string hex;
        Crypto::Key k;
        if (!(in >> id >> hex) || id == 0 || id > UINT32_MAX || !Crypto::FromHex(hex, k) || Crypto::IsZero(k)) return false;
        client = uint32_t(id);
        secret = k;
        return true;
    }

    void SaveSessionFile(Session& session, const std::filesystem::path& file)
    {
        if (file.empty() || !session.IsClient() || !session.IsConnected()) return;
        const std::string text = std::format("{} {}\n", session.GetLocalClient(), Crypto::ToHex(session.GetResumeSecret()));
        std::error_code ec;
        if (std::filesystem::is_regular_file(file, ec) && FileSystem::ReadTextFile(file) == text) return;
        FileSystem::WriteTextFile(file, text);
        std::filesystem::permissions(file, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, ec); // a secret
    }

    void Bot::Attach(Session& session, std::string action, double period)
    {
        m_Session = &session;
        m_Action = std::move(action);
        // A game that steers its own bot (NetArena) reads this; the circle below is the fallback.
        GameState::SetBool("Net.Bot", true);
        m_Period = period;
        session.SetInputSource([this, &session](Entity) {
            // A circle of its own per client (radius and phase), changing direction now and then.
            const double id = double(session.GetLocalClient());
            const double angle = m_Time * (0.8 + 0.15 * id) + id * 1.7;
            return glm::vec2(float(std::cos(angle)), float(std::sin(angle)));
        });
    }

    void Bot::Update(float dt)
    {
        if (!m_Session) return;
        m_Time += dt;
        const InputAction* action = Project::GetActive() ? Project::GetInputActionMap().FindAction(m_Action) : nullptr;
        Key key = Key::Space;
        if (action)
            for (const auto& binding : action->Bindings)
                if (binding.Source == InputSource::Key)
                {
                    key = Key(binding.Code);
                    break;
                }
        if (m_Down)
        {
            Input::SimulateKey(key, false);
            m_Down = false;
        }
        else if (m_Time >= m_Next && m_Session->IsConnected())
        {
            Input::SimulateKey(key, true);
            m_Down = true;
            m_Next = m_Time + m_Period;
        }
    }

    bool Launch(Session& session, SceneManager& scenes, const SessionSettings& settings, const LaunchOptions& options, std::string* error)
    {
        if (!scenes.GetActiveScene())
        {
            if (error) *error = "no scene is running";
            return false;
        }
        if (!Launch(session, *scenes.GetActiveScene(), settings, options, error)) return false;
        session.Follow(scenes);
        return true;
    }

    nlohmann::json Report(const Session& session)
    {
        using json = nlohmann::json;
        json r;
        r["Role"] = session.IsServer() ? (session.IsHost() ? "host" : "server") : session.IsClient() ? "client" : "none";
        r["Client"] = session.GetLocalClient();
        r["Connected"] = session.IsConnected();
        const SessionStats st = session.GetStats();
        r["Tick"] = st.Tick;
        r["Stats"] = { { "NetworkedEntities", st.NetworkedEntities }, { "SnapshotsSent", st.SnapshotsSent }, { "SnapshotsReceived", st.SnapshotsReceived },
                       { "SnapshotsDropped", st.SnapshotsDropped }, { "SnapshotBytes", st.SnapshotBytes }, { "RpcsSent", st.RpcsSent }, { "RpcsReceived", st.RpcsReceived },
                       { "RpcsRejected", st.RpcsRejected }, { "InputsReceived", st.InputsReceived }, { "InputsMissed", st.InputsMissed }, { "Corrections", st.Corrections },
                       { "TickMs", st.TickMs }, { "AverageTickMs", st.AverageTickMs }, { "MaxTickMs", st.MaxTickMs },
                       { "SceneGeneration", st.SceneGeneration }, { "SceneChanges", st.SceneChanges }, { "LastSceneLoadMs", st.LastSceneLoadMs },
                       { "LoadTimeouts", st.LoadTimeouts } };
        r["Scenes"] = json::array();
        for (const NetScene& scene : session.GetScenes())
            r["Scenes"].push_back({ { "Path", scene.Path }, { "Additive", scene.Additive }, { "Generation", scene.Generation } });
        auto connection = [](const ConnectionStats& c) {
            return json{ { "RttMs", c.RttMs }, { "LossPercent", c.LossPercent }, { "SentBytesPerSecond", c.SentBytesPerSecond },
                         { "ReceivedBytesPerSecond", c.ReceivedBytesPerSecond }, { "BytesSent", c.BytesSent }, { "BytesReceived", c.BytesReceived },
                         { "PacketsSent", c.PacketsSent }, { "PacketsReceived", c.PacketsReceived }, { "ReliableResent", c.ReliableResent } };
        };
        if (const auto* conn = session.GetServerConnection()) r["Connection"] = connection(conn->GetStats());
        r["Clients"] = json::array();
        for (const auto& c : session.GetClients())
        {
            json entry = connection(c.Stats);
            entry["Id"] = c.Id;
            entry["Connected"] = c.Connected;
            entry["Relevant"] = c.Relevant;
            entry["Ready"] = c.Ready;
            entry["ReadyGeneration"] = c.ReadyGeneration;
            entry["LoadMs"] = c.LoadMs;
            r["Clients"].push_back(std::move(entry));
        }
        r["Entities"] = session.DescribeEntities();
        return r;
    }

}
