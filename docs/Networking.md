# Networking

Multiplayer for Zamin games: a UDP transport of its own — since transport version 2 **encrypted and authenticated**
(X25519 key agreement, ChaCha20-Poly1305 on every packet, replay protection, an optional pinned server key and
password; [section 7](#7-security)) —, a server-authoritative replication session with client-side prediction and
snapshot interpolation, RPCs from C++ and from Visual Script graphs, a dedicated server (`ZaminPlayer --server`), Play
with clients in the editor with a Network panel and a link conditioner, and the **Net Arena** sample. Since session
protocol 2 the session lives across **scene changes the server drives** ([scene changes](#scene-changes)), **entity
references** name spawned entities on every side ([entity references](#entity-references)), server hit checks can be
**lag compensated** ([lag compensation](#lag-compensation)) and snapshots are **quantized** ([quantization](#quantization)).
Linux only, like the rest of the engine. What is not done is listed plainly in [section 9](#9-what-is-not-done).

![Net Arena: two clients of one dedicated server, each through 50 ± 10 ms of latency and 5% loss](images/networking-netarena-two-clients.jpg)

## Contents

1. [Quick start](#1-quick-start)
2. [How it works](#2-how-it-works)
3. [Components](#3-components)
4. [C++ scripts](#4-c-scripts)
5. [Visual Script](#5-visual-script)
6. [The Player and the editor](#6-the-player-and-the-editor)
7. [Security](#7-security)
8. [Monitoring](#8-monitoring)
9. [What is not done](#9-what-is-not-done)
10. [Measured numbers](#10-measured-numbers)
11. [Tests](#tests)

## 1. Quick start

```bash
# a dedicated server (no window) and two players
build/bin/ZaminPlayer Projects/NetArena --server --port 7777
build/bin/ZaminPlayer Projects/NetArena --connect 127.0.0.1:7777
build/bin/ZaminPlayer Projects/NetArena --connect 127.0.0.1:7777 --net-conditioner latency=50,jitter=10,loss=5

# the same with the server's key pinned and a password
build/bin/ZaminPlayer Projects/NetArena --server --server-identity server.key --password-file password
build/bin/ZaminPlayer Projects/NetArena --connect 127.0.0.1:7777 --server-key server.pub --password-file password
```

In the editor: **Window > Network**, tick **Play: the editor hosts, the others are clients**, choose the number of
players and press **Play** — the editor is the host (a server that plays as client 0) and the other players start as
ZaminPlayer windows connected to it. **Stop** ends the session and closes them.

A game without a session (Play alone, an exported single-player game) is its own server: `IsServer` is true, every
RPC runs at once, `Net::Spawn` is a plain `Instantiate`. The same scripts work in both.

## 2. How it works

The layers, bottom up (`Zamin/src/Zamin/Network`):

| Layer | File | What it does |
|---|---|---|
| Codec | `NetCodec.h` | A bounds-checked reader / writer: integers, LEB128 varints, floats (NaN / infinity refused), strings with a maximum length, and a tagged encoding of script values with limits on depth (8), items (256 per array / object, 4096 in all) and string size (1 KiB). A read past the end fails the reader, never the process. |
| Sockets | `NetSocket.h` | Non-blocking UDP over POSIX sockets (IPv4, 1 MiB buffers, datagrams of at most 1200 bytes); an in-process `LoopbackNetwork` for tests and benchmarks; the `LinkConditioner` that wraps any socket and delays (latency ± jitter), drops, duplicates and reorders what it sends. |
| Connection | `NetConnection.h` | Packet sequence numbers with an ack and a 32-bit ack field in every packet, RTT (smoothed) and loss (over the last 256 packets whose fate is known), a **reliable-ordered channel** (message ids, resends after 1.5 RTT, delivery in order and exactly once), an **unreliable channel**, **fragmentation** of both up to 256 KiB a message (1000-byte fragments; an unreliable message with a lost fragment is dropped after 1 s), keep-alives, traffic statistics. |
| Crypto | `NetCrypto.h` | Thin wrappers over **libsodium** (no primitive of our own): X25519, ChaCha20-Poly1305 (IETF), BLAKE2b, HMAC-SHA-256, constant-time comparison, the system's random numbers; the replay window; server identity key files. |
| Transport | `NetTransport.h` | The handshake (version 2, [section 7](#7-security)): a 256-byte padded connect request (the reply is smaller: no amplification) with the transport version, the game's protocol version, the project id and the client's ephemeral X25519 key; a **stateless challenge token** (an HMAC of the address, the nonce, the client's key and the time) the client must echo before the server keeps any state, with the server's identity key; a response with the resume and password proofs sealed to that key; an accept sealed with the session key. Every later packet is **sealed** (a 64-bit counter, the body encrypted, a 16-byte tag) and checked against a **replay window**. Then timeouts (10 s), graceful goodbyes (sealed), **per-client rate limits** (token buckets: 300 packets / 256 KiB a second, a client over its limit for 3 s is kicked), a malformed-packet kick (64 in a row), **max clients**, and **session resume**: a client that lost its connection (or a new process with its saved session file) gets its client id back within 30 s by proving the resume secret of its last session. |
| Session | `NetSession.h` | One per scene: replication, prediction, interpolation, RPCs, connection events. `Scene::UpdateRuntime` drives the session attached to the scene. |

**The server** runs the game at a fixed tick (30 Hz by default, `--tick-rate`). Every tick it applies one input per
client to the entities that client owns with a predicted Network Transform, and builds each client's **snapshot**:
the entities relevant to it, each **delta-compressed against the last snapshot that client acknowledged** — only the
position, rotation, scale, owner and replicated values that changed since; an entity the client does not have yet
comes with its spawn data (its prefab, or the UUID of the scene's own entity, and the names of its replicated
values); an entity that left its interest or was destroyed is listed as removed. Unchanged entities cost nothing.
A snapshot holds at most `SnapshotBudget` bytes of entity data (900: one packet); the rest is sent round-robin in the
next snapshots. Snapshots are unreliable; the client acknowledges the newest it decoded with every message, and the
server keeps the last 32 a client was sent as baselines.

**Interest**: an entity is relevant to a client when it is within the relevance radius (the entity's own, or the
session's 40 m) of the client's first owned entity, when it is `AlwaysRelevant`, when the client owns it, or always
while the client owns nothing. 10% of hysteresis keeps an entity at the edge from flickering. A client hides a scene
object that is out of its interest and shows it again later; a spawned entity is despawned and spawned again.

**Clients** show the other entities **interpolated** between snapshots, `InterpolationDelay` (0.1 s) behind the
server clock they estimate from the snapshots' ticks. The entities a client owns whose Network Transform says
`Predict` are moved at once from the client's input at the server's tick rate (**client-side prediction**); every
input carries a sequence number and is sent (as two 16-bit fractions) until the server acknowledges it, and when the
server's state arrives the client takes the server's position and replays the inputs the server has not processed
yet (**reconciliation**). Both sides run exactly the same movement (`Session::Move`), so the correction is zero unless
the server dropped or clamped something.

**Replicated values** are written into the client's script after they arrive (a C++ field through its reflection,
a graph variable through `Machine::SetVariable`), and only when they differ: then `ZM_REPLICATED_NOTIFY`'s callback /
the graph's `Event.Rep` run.

### Scene changes

![Two clients loading the server's Arena behind their loading screens](images/networking-scene-change.jpg)

A session that follows the game's `SceneManager` (`Session::Follow`; the Player, the dedicated server and the editor's
Play do it through `Net::Launch`) lives across scene changes. **The server drives them**: `Session::LoadScene(path,
Single | Additive)`, `UnloadScene`, the graph's `Net.ServerLoadScene` — or any scene load of the server's own game (a
script's `LoadScene`, `LoadSceneAsync`) — raises the **scene generation** and tells every client the server's set of
scenes (the first Single, the others Additive, each with the generation that loaded it). A client loads what it does
not have **in the background** (`LoadSceneAsync`; the Player draws a loading screen with the scene's name and a
progress bar), unloads what the server closed, and answers **ready for generation N**. Until then the server sends it
no snapshot of the new scenes and takes no input from it (snapshots and inputs carry the generation; an old one still
on its way is dropped); a client that is not ready after `SceneLoadTimeout` (30 s) is kicked with
`DisconnectReason::LoadTimeout` ("did not load the server's scene in time"). The server's own load runs in the
background too; it sends nothing until it is in.

- **Who hears what**: the server's game hears `Net.SceneLoaded` (payload: the client id; graphs: **Event.NetworkSceneLoaded**
  with Client, Generation and Scene) once for every client that has loaded a change and once for the host's player; a
  client hears it once, for itself. A *new* client hears `Net.ClientConnected` only once it has the server's scenes, so
  the usual "spawn a player on Client Connected" also works for late joiners into a changed scene.
- **Late joiners and resumed clients** start in their own start scene and are told the server's set at once (with the
  welcome); a resumed client (its session file after a kill) loads it and has its player back — no event.
- **Additive scenes** load and unload on every side; sub-scenes come with the scene that has them on each side.
- **DontDestroyOnLoad**: a networked entity the server keeps in the DontDestroyOnLoad scene keeps its network id and
  state across changes, and every client moves its copy there too (the snapshot says so).
- The scene objects of a new scene get network ids in UUID order on the server (both sides have them); everything of
  the old scenes is forgotten, not "destroyed" (the clients' scenes went too).

### Entity references

An `EntityRef` field (`ZM_REPLICATED`), a replicated graph variable of type Entity / Entity[] and an Entity argument of
a C++ or graph RPC name the same entity on every side. On the wire a **spawned networked entity goes by its network
id** (its UUID is each side's own), a scene object by its UUID (the same everywhere), a UUID of nothing on the sending
side as 0. The receiver maps it back to its own entity: a replicated reference to an entity it does not have yet (it
comes in a later snapshot, the snapshot budget sends entities in turns) **waits up to a second** before it is written
as null, and is written again when the entity arrives; an RPC waits (up to its second) for the entities its arguments
name; a **despawned** entity's references become **null** (0). Entities inside struct values are not mapped.

### Lag compensation

![The debug view: the shot's ray, the target's hitbox where the shooter saw it (cyan, green when hit) and where it is now (red)](images/networking-lag-compensation.jpg)

A client shows the others **in the past** (`InterpolationDelay` behind its estimate of the server's clock, which is
itself a one-way trip late), and its shot reaches the server another one-way trip later: a server that checks a
hitscan shot against where the targets are *now* misses a moving target the player aimed at exactly. So the server
keeps **`RewindHistorySeconds` (1 s) of the networked hitboxes** — every entity with a Network Identity and a collider
(Circle / Box 2D, Sphere / Box / Capsule 3D; `NetHitbox.h`: the shapes and ray tests, no physics world) — a pose every
tick, and every client sends its **view time** (its interpolation time, in 1/256 ticks) with its input and with every
server RPC it calls. `Session::RewoundRaycast(client, origin, direction, distance, ignore)` checks a ray against the
hitboxes **as that client saw them** (interpolated between the two recorded ticks, exactly as the client did); the
client's own entities stay where they are (it predicted them). `Session::RewindScope` moves the transforms there for game
code that measures by itself (the physics bodies stay); `Net::RewoundRaycast(*this, ...)` in a server RPC uses the
RPC's client and leaves the script's entity out; the graph node **Net.RewoundRaycast** (Client -1: the RPC's sender).

**The cap and the trade-off**: the rewind is at most `MaxRewindSeconds` (0.3 s: a round trip of 150-180 ms plus the
100 ms interpolation delay and a tick is compensated in full). The shooter gets "what I saw is what I hit"; the
target pays for it — it can be hit up to the rewind's length after it went behind cover on its own screen. The cap
limits how far that goes: a client with more latency is compensated only 0.3 s and has to lead its targets. Only
hit checks are rewound (not movement or physics); the history holds the networked hitboxes only (check the static
world — walls — with the physics raycast and compare the distances).

The Network panel's **Show lag compensation** draws every rewound raycast for 1.5 s (DebugDraw): the ray, the target's
hitbox (the one hit, else the one the ray passed closest to) where the shooter saw it (cyan; green when hit) and where it
is now (red), a line between them, "rewound N ms".
`SessionStats` counts the rewinds, the last one's length and their average cost.

### Quantization

Snapshot positions and scales go in **steps of `PositionPrecision` / `ScalePrecision`** (1 mm) and Euler rotations in
steps of `RotationPrecision` (0.0005 rad, 0.03°). The server's state *is* the quantized one, so every side has exactly
the same values (at most half a step from the server's own: 0.5 mm); a changed part goes as the **change from the
client's baseline in steps**, a zig-zag varint per axis (one byte for up to 63 steps; absolute for a new entity) instead
of three 32-bit floats. A step whose reciprocal is a whole number counts in exact decimals (500 m is 500 000 steps and
back exactly 500). A predicted entity's position is kept on the grid on both sides, so prediction and reconciliation
stay exact. The precisions travel in the welcome; 0 keeps 32-bit floats (`ZAMIN_NET_PRECISION=0` for measurements,
`ZaminBench --net --precision 0`). Measured in [section 10](#10-measured-numbers): half the bytes per entity update.

### Reconnect

**Reconnect**: a client whose connection times out tries to resume for 20 s on its own; the server keeps the
client's entities while the client may come back (`Disconnected` with `Resumable`), and the game hears of a departure
(`Net.ClientDisconnected`) only when it is final (a goodbye, a kick, or the resume time ran out). With
`--net-session-file` a client that was killed resumes its session after a restart.

## 3. Components

**Network Identity** (`NetworkIdentityComponent`) makes an entity part of the networked game: the server gives it a
network id and an owner (a client id, 0: the server), `AlwaysRelevant`, `RelevanceRadius`. The scene's own entities
with one are matched by UUID on both sides; entities spawned at runtime come from their prefab (`Net::Spawn`, the
`Net.Spawn` node). **Network Transform** (`NetworkTransformComponent`): `Interpolate`, or `Predict` with `MoveAction`
(an input vector of the project's input map), `MoveSpeed`, `Plane` (XY for 2D, XZ for 3D), an optional rectangle
(`ClampToBounds`, `BoundsMin`, `BoundsMax`) and `InterpolationDelay`. Both in [Components.md](Components.md#networkidentitycomponent).

## 4. C++ scripts

`#include <Zamin/Zamin.h>` brings `Zamin/Network/Net.h`. Replicated fields and RPCs are registered with the class:

| Macro / function | Meaning |
|---|---|
| `ZM_REPLICATED(Class, Field)` | A field the server sends to the clients (float, int, bool, vec2/3/4, string, EntityRef, enum; not curves) |
| `ZM_REPLICATED_NOTIFY(Class, Field, Callback)` | The same, and `Callback()` runs on a client when a new value arrived |
| `ZM_SERVER_RPC(Class, Method, "Param" ...)` | A client calls it, the server runs it — for an entity the client owns, or any entity with `.AnyClient()` |
| `ZM_CLIENT_RPC(Class, Method, ...)` | The server calls it, the entity owner's client runs it |
| `ZM_MULTICAST_RPC(Class, Method, ...)` | The server calls it, the server and every client the entity is relevant to run it |
| `.Unreliable()` | An RPC that may be lost (frequent cosmetic calls); the default is reliable and ordered |
| `Net::CallRpc(*this, "Method", args...)` | Calls an RPC of this script with typed arguments (false and a warning when this side may not) |
| `Net::IsServer(*this)`, `Net::IsClient(*this)`, `Net::IsOwner(*this)` | The role of this process; whether this side owns the entity (a client: its own; the server and the host: the server's) |
| `Net::LocalClient(*this)`, `Net::OwnerOf(*this)`, `Net::RpcSender()` | The local client id, the entity's owner, the client that called the RPC running now |
| `Net::Spawn(*this, "Prefabs/X.zprefab", position, owner)`, `Net::Despawn(*this, entity)` | Server: networked prefab spawn / despawn |
| `Net::SessionOf(*this)` | The `Net::Session` (statistics, `GetClients`, `SetInputSource` ...) or nullptr |
| `Net::LoadScene(*this, "Scenes/X.zscene", mode)` | Server: loads a scene on every side ([scene changes](#scene-changes)); without a session a plain `LoadScene`; false on a client |
| `Session::LoadScene(path, mode)`, `UnloadScene(path)`, `GetSceneGeneration()`, `GetScenes()`, `GetSceneLoad()` | The same on the session; the generation, the server's scene set, a client's load in progress (the loading screen) |
| `Net::RewoundRaycast(*this, origin, direction, distance)` | Server, in a server RPC: a ray against the networked hitboxes as the RPC's client saw them ([lag compensation](#lag-compensation)) |
| `Session::RewoundRaycast(client, ...)`, `Session::RewindScope scope(session, client)`, `ViewTimeOf(client)` | The same for any client (`compensate` false: as they are now); the hitboxes moved where the client saw them while the scope lives; the server time it saw |

RPC parameters use the types of `ZM_METHOD`; their arguments are checked against the parameter types on receipt
(a fraction for an `int`, a string for a vector, the wrong count — refused and counted); Entity arguments are mapped
through network ids ([entity references](#entity-references)). Connections reach scripts as messages: `OnMessage` gets
`"Net.ClientConnected"` / `"Net.ClientDisconnected"` with the client id as the payload (on the server; the host counts
as client 0; a new client once it has the server's scenes) and `"Net.SceneLoaded"` (the client in the new scenes: on
the server per client and for the host, on a client for itself).

```cpp
#include <Zamin/Zamin.h>
using namespace Zamin;

class Collector : public ScriptableEntity
{
public:
    int Score = 0;

    void OnUpdate(Timestep) override
    {
        // The owner asks; the server decides.
        if (Net::IsOwner(*this) && Input::IsActionJustPressed("Collect"))
            Net::CallRpc(*this, "Collect", GetWorldPosition());
    }
    void Collect(glm::vec3 at)
    {
        if (!Net::IsServer(*this) || glm::length(at - GetWorldPosition()) > 2.0f) return; // validate what a client says
        ++Score;                                // replicated to everyone
        Net::CallRpc(*this, "Sparkle", at);     // an effect on every side
    }
    void Sparkle(glm::vec3 at) { ZM_INFO("collected at {:.1f}, {:.1f} by client {}", at.x, at.y, Net::OwnerOf(*this)); }
    void OnScore() { ZM_INFO("score is now {}", Score); }
};

ZM_REGISTER_SCRIPT(Collector,
    ZM_REPLICATED_NOTIFY(Collector, Score, OnScore),
    ZM_SERVER_RPC(Collector, Collect, "At"),
    ZM_MULTICAST_RPC(Collector, Sparkle, "At").Unreliable())
```

## 5. Visual Script

![The ArenaRules graph: Net.Spawn on Event.ClientConnected, Event.Rep of a replicated variable, a server RPC and a multicast](images/networking-graph-rpc.jpg)

A graph defines its own RPCs in the **Network RPCs** section of the properties column: a name, the kind (Server,
Client, Multicast), Reliable, Any client (server RPCs) and typed parameters (any data type; renames keep the wires).
**Event.Rpc** handles one (its outputs: `Sender` and the parameters), **Net.CallServerRpc / Net.CallClientRpc /
Net.CallMulticastRpc** call one (their inputs: the parameters); the node library lists them under **Network RPC**
for every RPC of the graph. A variable's **Replicated** toggle sends it to the clients; **Event.Rep** (Name: the
variable) runs on a client when a new value arrived.

| Node | Pins | Meaning |
|---|---|---|
| `Net.IsServer`, `Net.IsClient` | → Value | The role of this process (no session: server) |
| `Net.IsOwner` | Target → Value | This side owns the entity |
| `Net.LocalClient`, `Net.OwnerOf`, `Net.OwnedEntity` | (Target / Client) → Value | Client ids and the client's first entity |
| `Event.ClientConnected`, `Event.ClientDisconnected` | → Client | On the server (the host is client 0) |
| `Event.Rpc` | Name → Sender, parameters | Handles a graph RPC |
| `Event.Rep` | Name | A replicated variable got a new value (client) |
| `Net.CallServerRpc`, `Net.CallClientRpc`, `Net.CallMulticastRpc` | Name, parameters | Calls a graph RPC of the graph's own entity |
| `Net.Spawn` | Path, Position, Owner → Value | Server: spawns a networked prefab (nothing on a client) |
| `Net.Despawn` | Target | Server: despawns a networked entity |
| `Net.ServerLoadScene` | Path, Additive → Value | Server: loads a scene on every side (false on a client; without a session the game loads it) |
| `Event.NetworkSceneLoaded` | → Client, Generation, Scene | A player is in the new scenes (server: per client and the host; a client: itself) |
| `Net.RewoundRaycast` | Origin, Direction, Distance, Client → Hit, Entity, Point, Distance, Rewound | A ray against the networked hitboxes as the client saw them (Client -1: the RPC's sender; Rewound: seconds) |

These need **`.zgraph` format 7** (`"Rpcs"`, the `"Replicated"` key of a variable) and, for the last three, **format
8**; files of format 1–7 load unchanged and are saved in the current format (9 since the [world streaming
nodes](VisualScripting.md#world-streaming)); a format 6 file with networking nodes, or a format 7
file with the format 8 nodes, is refused. The bytecode cook (format 2)
keeps the RPCs and the replicated flags. Validation: an unknown RPC, the call node of another kind, two handlers of
one RPC, `Event.Rep` of a variable that is not replicated, reserved or duplicate parameter names, more than 32 RPCs
/ 16 parameters / 64 replicated variables. Details: [VisualScripting.md](VisualScripting.md#networking).

## 6. The Player and the editor

| Option | Meaning |
|---|---|
| `--server [--port N]` | A dedicated server: no window, no rendering, no sound device; the scene runs at the tick rate in real time; a status line every 5 s (tick, clients, entities, tick cost, bandwidth, RTT); Ctrl+C / SIGTERM stop it |
| `--connect host:port` | Join (`127.0.0.1:7777`, a host name works too); `--headless` without a window |
| `--max-clients N`, `--tick-rate N` | The server's limits (16, 30 Hz) |
| `--net-conditioner latency=..,jitter=..,loss=..,dup=..,reorder=..,seed=..` | This side's outgoing packets through the link conditioner |
| `--net-session-file <file>` | `<client id> <resume secret>` (readable by its owner only): a restarted client resumes its session. A file of networking v1 (a 64-bit token) does not load: that client starts a new session |
| `--server-identity <file>` | Server: its identity key (64 hex digits; made when missing, readable by its owner only; the public key is written next to it as `<file>.pub`). Default: `~/.local/share/zamin/<game>/server-identity.key`. The server logs the public key |
| `--server-key <hex\|file>` | Client: pin the server's public key (the 64 hex digits, or the `.pub` file); another key is refused (`the server's key is not the pinned one`). Without it the key is trusted on first use |
| `--password <text>`, `--password-file <file>` | The server's password, on both sides (the file: its first line, which keeps it out of the process list); a client without it, or with another, is refused (`wrong password`) |
| `--net-bot` | A bot plays (NetArena steers to the nearest coin; other games: a circle and a Collect key now and then) |
| `--net-report <file.json>` | Role, statistics, connections and every networked entity with its replicated values at exit |
| `--quit-after S` | Stop after S seconds |

The dedicated server and headless clients run the game in a `SceneManager` without a GPU (`SceneManager::SetHeadless`:
nothing is uploaded), so they follow scene changes like the windowed Player, which shows a **loading screen** (the
scene's name, a progress bar) while it loads the server's scenes. `ZAMIN_NET_PRECISION=<metres>` sets the snapshot
quantization's position step (0: floats) and `NETARENA_ROUND_SECONDS` NetArena's round length (tests).

The game's project id (a hash of its name) and protocol version (a hash of its version) are part of the handshake:
another game or another version is refused with a reason.

![The Network panel during Play with 3 players through the 100 ms / 5% loss preset](images/networking-editor-panel.jpg)

**The Network panel** (Window > Network): the session (role, port, tick, entities, tick cost — last, average, max —,
snapshots and RPCs sent / received / rejected), every client (address, RTT, loss, download and upload KB/s, entities
in its snapshot, whether it is ready in the server's scenes and how long its last load took), the scene set and its
**generation** with **Load on every side** (a scene file, Additive), the snapshots' average size and quantization,
**Show lag compensation** with the rewind count, the client processes, **Play with clients** (players 1–8, port, clients without windows for tests),
the **link conditioner** (latency, jitter, loss, duplication, reordering, a 100 ms / 5% loss preset; the host's packets
at once, client processes when they start) and the session log. The inspector has the Network Identity and Network
Transform sections.

![The Network panel's Security section: encrypted, the host's key, a test client refused for its wrong password](images/networking-security-panel.jpg)

**Security** in the panel: the cipher suite, the host's key (its fingerprint, the whole key in the tooltip, Copy),
whether the client processes pin it (**Clients pin the host's key**, on by default: they get `--server-key`) and
whether a password is required (**Password**, given to the client processes too), the refusals (tampered / forged and
replayed packets, wrong passwords, old versions, refused resumes) and two test buttons that start a headless client
with **the wrong password** or **another server key** and show why it was refused. The host keeps its identity in the
project's data folder like a dedicated server.

## 7. Security

Transport version 2 protects every packet after the handshake. Everything is built from **libsodium**'s primitives
(`NetCrypto.h`; nothing of our own below them); the handshake follows the shape of Noise's NK pattern (the client
knows, or learns, the server's static key; both sides add ephemeral keys):

1. **Request** (client → server, padded to 256 bytes): versions, project, a random nonce and the client's ephemeral
   X25519 public key `ce`.
2. **Challenge** (server → client, 75 bytes, no state kept): the token `HMAC-SHA-256(per-run key, address, nonce,
   5-second bucket, ce)` and the server's identity public key `ss`. A client that pins a key (`--server-key`) and
   sees another stops here: `ServerKeyMismatch`.
3. **Response** (client → server): the token back, the request's fields and, sealed with a key derived from
   `X25519(ce, ss)` and the transcript hash (versions, project, nonce, `ce`, `ss`): the resume id with its proof
   `HMAC(resume secret, transcript)` and the password proof `HMAC(BLAKE2b(password), transcript)`. Only the holder
   of the server's identity secret can open it; the password itself never travels, not even encrypted.
4. **Accept** (server → client): a fresh server ephemeral key `se` and, sealed with the session's accept key, the
   client id. The session keys come from both agreements (`X25519(ce, ss)` and `X25519(ce, se)`) and the whole
   transcript: one key per direction, an accept key, a 64-bit connection id and the **resume secret**. A client that
   can open the accept talks to the server whose key the challenge named.
5. **Data / Disconnect**: `magic, type, 64-bit counter` in clear (authenticated), the body encrypted with
   ChaCha20-Poly1305 under the direction's key with the nonce `(direction, counter)`, then a 16-byte tag. A packet
   whose tag does not check out is dropped *before* it is counted against the client's rate budget or malformed
   limit (a spoofed source cannot get a client kicked); a counter seen already or more than 1024 behind the highest
   is dropped as a replay; within that window packets may arrive in any order (the conditioner's reordering).

What this protects now:

- **Confidentiality and integrity** of everything after the handshake: snapshots, inputs, RPCs, goodbyes. Tampered,
  forged, truncated or extended packets are refused (`ServerCounters::AuthFailed`), replayed ones too (`Replayed`).
- **Forward secrecy**: the session keys need the server's ephemeral secret, which is never stored; a stolen identity
  key does not open recorded sessions (it does let the thief impersonate the server from then on).
- **Server authentication** when the client pins the key: a man in the middle cannot show the pinned key, and cannot
  open the response or make the accept without its secret. **Without pinning it is trust on first use**: the first
  connection takes whatever key the server shows (a man in the middle *at that moment* is not detected), and the
  transport then holds every reconnect of that client to the same key. The key is not remembered across client
  restarts (there is no known-servers file): pin it with `--server-key` for that. The server logs its key; the editor's
  client processes pin the host's key by default.
- **Session resume without a bearer token on the wire**: the resume secret is derived on both sides from the
  session's keys and never sent; a resume proves it with an HMAC bound to the new handshake. Each session derives its
  own, so an old one (or a guessed one, or another client's) gets a new client id instead (`ResumeRefused`). The
  session file holds it (mode 0600).
- **An optional password** (`--password` / `--password-file`, `TransportSettings::Password`): checked in the
  handshake before any state is created; a wrong one is denied with `WrongPassword`.
- **Old clients are refused clearly**: the versions sit where version 1 had them and the denial has the version 1
  layout, so a v1 client reads `wrong protocol version` (and a v2 client hears the same from a v1 server).
- As before: bounds-checked decoding everywhere (fuzz tests of the decoders, of a server and of the sealed path),
  no state before the challenge, padded requests, rate limits, `MaxClients`, the malformed kick, at most 60 RPCs a
  second, and **server authority** (clients send only input and server RPCs; one input a tick; RPCs only for owned
  entities with arguments of the declared types). Game code still validates what an RPC asks for.

What is **still not** protected:

- **Denial of service**: Deny packets and the handshake's first two packets are not authenticated (an on-path
  attacker can refuse a connection for you, as it could by dropping packets); a flood of valid-looking requests costs
  the server an HMAC each and a client that passes the challenge two X25519 agreements; there is no protection
  against a volumetric DDoS beyond the kernel, the rate limits and the challenge.
- **Passwords are only as strong as they are**: an attacker who is the server (or a man in the middle of an unpinned
  first connection) gets an HMAC proof it can try a dictionary against offline. Use a long random password, and pin.
  `--password` is visible in the process list (use `--password-file`); the editor passes the host's password to its
  client processes on the command line.
- **Cheating beyond server authority**: a modified client can still send any input and any allowed RPC (aimbots,
  automation); every entity in a client's interest is sent with all its replicated values (wall hacks see them).
- No accounts, bans or per-player identities (a password is shared), no key rotation within a session (2^64 packets
  per direction are far beyond a session), no certificate chains (a pinned key is the trust anchor), no protection of
  the traffic's size and timing (an observer still sees how much is sent, and when).

## 8. Monitoring

- `Session::GetStats()`: tick, networked / replicated entities, snapshots sent / received / dropped and their bytes,
  RPCs sent / received / rejected, inputs received / rejected / missed, malformed messages, corrections, tick cost, the
  scene generation, scene changes and the last one's time, load timeouts, rewinds (count, last length, average cost,
  history frames); `GetClients()`: per client the connection statistics (RTT, loss, bytes per second, packets,
  resends), entities in its snapshot, acked tick, rejections, ready (and for which generation, its load time);
  `GetLog()`: the session's own log.
- The **Network** profiler scope (`ZM_PROFILE_SCOPE("Network")`) around the session's work each frame.
- The dedicated server's status line, `--net-report`, the Network panel, and `ZAMIN_NET_STATE_LOG=N` (tests): a
  `NETSTATE tick=...` line every N ticks with the server's state of every entity, logged identically by the server
  (what it sends) and the clients (what they decoded).

## 9. What is not done

- Accounts / per-player authentication, a remembered list of known server keys (trust on first use lasts one client
  run), NAT traversal / relays, IPv6, host migration, matchmaking, voice (security limits: [section 7](#7-security)).
- Prediction of anything but a Network Transform's movement (no physics rollback; networked rigid bodies are not
  synchronised on clients), extrapolation. Lag compensation rewinds hit checks against the networked hitboxes only
  (the colliders' shapes, not physics bodies or animated bones), at most 0.3 s back.
- Entity references inside struct values (RPC arguments, graph struct variables) are not mapped; curve fields are not
  replicated.
- Scene changes: a client's own scene loads are not prevented (they leave the networked game out of step); RPCs from
  the server that come more than a second before a slow client has loaded their entity are dropped; a sub-scene's
  networked entities are scene objects only if both sides load it from the same file.
- No per-client bandwidth adaptation beyond the snapshot budget; a client that stops acknowledging gets full
  snapshots until its timeout; replicated script values (not transforms) are not quantized.
- Graph RPCs run on the graph's own entity; graphs cannot call C++ RPCs by node (C++ can).

## 10. Measured numbers

On a 4 vCPU Intel Xeon @ 2.10 GHz VM (Linux, no GPU), localhost:

| What | Result |
|---|---|
| `Tests/network_integration_test.py` (Debug): a dedicated server + 2 headless bot clients of NetArena for 30 s, every side through 50 ± 10 ms and 5% loss | RTT 151 / 153 ms, loss 2.7–6.2%; per client 1.9 KB/s down, 1.6 KB/s up; server tick 0.37 ms on average (max 4.6 ms); 82 coins collected, the bursts on both clients; 28 ticks compared on all sides, 0 different; a killed client resumed with its id |
| Dedicated server (Debug) with 2 windowed clients through 50 ± 10 ms one way | RTT 83–102 ms; server out 4–5 KB/s in all, tick 0.2–0.3 ms |
| `ZaminBench --net` (Release, 64 clients, 1000 moving entities, 30 m interest, 900-byte budget) | session tick 6.1 ms (p95 7.6), server frame 6.4 ms, client frame 1.1 ms, 27.6 KB/s per client (the budget), 105 entities per client (`Tests/Baselines/net-release.json`); Debug: 31 ms a tick |
| The cost of the packet protection (same computer, same day, best of 3) | +16 bytes a packet (1.7% of a snapshot stream at 30 packets a second); seal + open 2.5 µs a 941-byte packet, 2.6 µs a full one; session tick 5.92 → 6.11 ms with 64 clients (+3%, near the run-to-run spread); a handshake's key work 0.23 ms for both sides together ([Benchmarks.md](Benchmarks.md#network-replication-zaminbench---net)) |
| `Tests/network_integration_test.py` with encryption, a pinned server key and a password (Debug) | 25/25 checks; RTT 150 / 153 ms, 2.2–2.6 KB/s down, 2.0–2.2 KB/s up per client; the wrong password and a wrong pinned key refused with their reasons |
| Scene changes (2026-11-29, the same VM): `Tests/network_integration_test.py` (Debug, headless, 50 ± 10 ms each way) | 32/32 checks; lobby -> arena with both clients: told -> ready 33 ms on each client, the server's own background load 66 ms; then a round every 9 s (generations 1-4 on every side); the client killed after the change came back in the lobby and loaded the server's arena; no client kicked |
| Scene changes in windowed Players (Debug, Mesa llvmpipe under xvfb, 800 x 450) and the editor host | told -> in the new scene 78–136 ms (the loading screen shows for that plus its 0.35 s fade); the editor host's own load 65–107 ms; under a parallel compile of the engine on all 4 cores one change took 3.5 s (the frames themselves were that slow) |
| Lag compensation, `Tests/network_integration_test.py` (bots firing at each other, 150 ms of RTT) | 39 shots, 38 hits, 8 of them hits only with compensation (the uncompensated check missed); rewound 216 ms in the median (the round trip + the 100 ms interpolation delay), at most the 300 ms cap |
| Lag compensation cost, `ZaminBench --net` (Release, a hitbox on every one of 1000 entities) | a rewound raycast against the 1000 hitboxes 138 µs (54 µs against them as they are now); recording their history 7.00 -> 7.43 ms a session tick (best of 3) - for a game with 2–64 players it is a few µs; in the editor's NetArena (Debug) 20–30 µs a shot |
| Quantization, `ZaminBench --net` (Release, 64 clients, 1000 moving entities, best of 7, same day) | 15.9 -> 8.0 bytes an entity update; within the 900-byte budget 1 777 -> 3 145 entity updates a second per client (+77%: the budget sends each entity more often), 28 267 -> 25 045 B/s per client; without a budget 49.3 -> 25.1 KB/s per client (-49%); session tick 6.89 ms (floats) -> 7.00 ms (more updates encoded); v2 6.87 ms the same day |
| Quantization, `Tests/network_integration_test.py` (2 runs each, `ZAMIN_NET_PRECISION=0` vs default) | the server's snapshots 97–100 -> 67–68 bytes on average (-32%); client A 77–80 -> 53 B a snapshot, 3.0 -> 1.9–2.5 KB/s down (the rest of a client's download is RPCs, acks and packet headers) |

The measured RTT is above the conditioner's 100 ms because acknowledgements ride on the next packet each way (the
server sends at its 30 Hz tick) and a conditioner releases a held packet when its socket is next polled (a 30 Hz
server polls every 33 ms).

## Tests

| Test | What |
|---|---|
| `ZaminTests --filter 'Net*'` (30 tests: 18 in `Tests/NetworkTests.cpp`, 12 in `Tests/NetworkGameTests.cpp`) | `NetworkGameTests.cpp`: a scene change on two clients with SceneManagers (no snapshot before ready, generations, events once per client, the DontDestroyOnLoad entity with its network id on every side, additive load and unload, the server game's own load followed); a client that can never load kicked after the timeout (`LoadTimeout`) while the other goes on; a late joiner into the changed scene (Net.ClientConnected, not a scene event; a scene object destroyed before it came is gone) and a killed client resumed into it with its player; the graph nodes (Net.ServerLoadScene on a client does nothing, Event.NetworkSceneLoaded on every side) and format 8 (format 7 loads unchanged, a format 7 file with a format 8 node refused); entity references (spawn order with a one-entity snapshot budget - nothing written while pending -, different UUIDs per side, RPC arguments both ways incl. an RPC before its entity's snapshot, arrays, scene objects by UUID, null after a despawn); lag compensation with 150 ms of RTT (hits with, misses without, 6 times in a row; the rewind length; RewindScope; the debug view), the cap (50 ms: clamped, missed), the graph node, the hitbox shapes; quantization error bounds and exact steps, deltas reproducing the server's state under loss / duplication / reordering (and the float path), fewer bytes than floats |
| `NetworkTests.cpp` (18) | codec round trips and bounds; a fuzz of every decoder and of a server; the crypto wrappers (seal / open with another key, nonce, aad, a changed byte; X25519 with a low-order key; the replay window; identity key files); every packet encrypted (a marker and the resume secret never on the wire), replayed packets dropped, every byte of a held packet tampered in turn and refused (the untouched original still accepted), truncated / extended / forged goodbyes refused without a kick, reordered packets accepted, a packet older than the window refused, a fuzz of 20 000 mutated sealed packets both ways (nothing delivered, the session goes on); a pinned key that does not match, the wrong password or none, a man in the middle who swaps the server key, trust on first use holding a reconnect to the first key, an old (version 1) client refused with the reason; 600 reliable messages each way (4 B – 3.5 KB, fragmented ones too) arrive exactly once and in order under 20% loss, 10% duplication, 10% reordering and jitter; fragmentation up to the cap and expiry; handshake rejections (wrong version, wrong project, full server, a forged token, a short request, no server); rate-limit kick; resume after a timeout, from a new process, a random or stale secret (a new client, not that one), expiry; snapshot replication with delta compression (an idle snapshot under 12 bytes); interest with hysteresis and hidden scene objects; prediction and reconciliation converging under 80 ± 20 ms and 10% loss, the clamp, a cheating input refused; RPC kinds, ownership, argument types, forged messages, AnyClient, rate limit, no session; a client reconnecting and a killed one resuming its player; graph RPCs, replicated variables with Event.Rep, connection events; format 7 validation, migration and the bytecode |
| `ctest -R NetworkIntegration` | `Tests/network_integration_test.py` (above): real processes, the conditioner, a SIGKILL and a resume, state agreement, RPC effects, RTT and bandwidth in `build/NetworkIntegration/summary.json`; the server's identity file and password, the clients pinning its key, a wrong password and a wrong pinned key refused, the session file's secret owner-only; the lobby -> arena change with both clients and the rounds, the killed client resumed into the changed scene, compensated hits that would have missed |
| `ctest -R BenchNetSmoke` | `ZaminBench --net` small: every client connected, a snapshot every tick, interest, positions equal to the server's |
| `ctest -R SampleNetArena` | NetArena alone in the Player: the bot collects coins through its server RPC and multicast |
| `Tests/network_editor_test.py` | the real editor under xvfb: a graph RPC call node from the node library, a new RPC with a parameter (saved in the current format, 9), then Play with 3 players through the 100 ms / 5% loss preset and a password — the Network panel lists both clients with their RTT, the lobby loads the arena on every side (generation 1, both clients ready) and the graph spawned a player in it for each, **Load on every side** loads it again (generation 2) and both client processes follow, the snapshots are quantized, the Security section says encrypted with the host's key, a test client with the wrong password is refused with that reason, Stop ends everything |
