# multiplayer!

## Index

* [LAN / LinkSol ZeroTier](#lan--linksol-zerotier)
* [LinkSol](#linksol)
  * [a dev server](#a-dev-server)
* [If it doesn't connect](#if-it-doesnt-connect)
* [Underneath it](#underneath-it)
* [Testing the runtime](#testing-the-runtime)

LAN through LinkSol ZeroTier, or online through LinkSol! these are two separate ways to play.

## LAN / LinkSol ZeroTier

use the game's LAN mode with everyone on the same LAN, or join the same LinkSol ZeroTier network to do it over
the internet. ZeroTier gives you the shared network, the game still uses LAN play.

in the launcher:

1. enable **Network** in **Settings > LAN play**.
2. if you're using ZeroTier, select its adapter in **LAN adapter**. auto normally picks your internet connection,
   which might not be the ZeroTier one!
3. use the game's LAN mode to host or join with your friends.

you don't need a LinkSol account for this. everyone needs to be on the same game version too, this port uses 12.0.1.

if you're editing the game's `.ini` directly, these go under `[Network]`:

```ini
network=1
lan_adapter=virtual
```

`virtual` looks for an active ZeroTier, Hamachi or Radmin adapter. you can also give `lan_adapter` a specific
adapter name or IPv4 address. empty or `auto` uses the default-route adapter. `all` sends broadcasts over every
adapter, but it's experimental, so picking the right adapter is preferable.

## LinkSol

the NSO replacement! this is for the game's online path, using LinkSol's community servers.

sign in on the launcher's **Online** page, enable online play, and let it install the game patches. the patches
change game code, so they need a recompile before they'll take effect. signing in before the first setup avoids
doing that recompile twice.

the launcher sets `network=1`, `linksol=1`, `linksol_server` and `linksol_user`, then passes your password to the game
through stdin. it doesn't put the password in the command line or the game's `.ini`.

inkypaint redirects the relevant server names, supplies account and friend services, and provides certificates
for the game's TLS. the trusted roots come from the host with the SwitchNet CA added, so firmware isn't needed
for that certificate store. this isn't just turning certificate verification off!

### a dev server

to test fests, saves or the server itself without touching LinkSol, run switchnet's dev server on the same
computer (`scripts/dev-server.sh setup`, `up`, then `run`, in the switchnet repo) and turn on **Dev server** on the
launcher's Online page, with the CA file that `scripts/dev-server.sh env` names. by hand, that is `linksol=1`,
`linksol_dev=1` and `linksol_ca_file=<the CA>` in the game's `.ini`.

the game then signs in at 127.0.0.1 with an account of this computer's own. the first sign-in makes it: the
runtime writes a random user name and password to `users/linksol-dev.ini` (mode 600), and the dev server makes an
account for a user name it doesn't know. delete the file for a new account. the dev server also starts each new
cloud save maxed out (the cloud half only: money, rank and level are in the game's own half).

the dev server's CA replaces the SwitchNet CA for the game's TLS too, not only for the sign-in, so the game's own
connections reach the dev server. its cloud save replaces the game's while it plays there, so test with a copy of
the save you care about.

launcher-specific details, including credential storage, are in the [macOS](../src/launcher/README.md) and
[Windows / Linux](../src/launcher-qt/README.md) docs.

## If it doesn't connect

say whether you're using LAN / ZeroTier or LinkSol, what happens when you try to join, and whether the other player
sees a disconnect. include the game log and your OS, CPU and GPU. a game hanging before it draws a window doesn't
by itself tell us the network is the problem!

[here's where to find the logs and what to include](TESTING.md).

## Underneath it

these are the runtime details if you're working on networking rather than just playing!

- `src/common/network/` handles host TCP/UDP sockets, polling, cancellation, timeouts, DNS and adapter discovery.
- `src/nx/hle/services/network/` implements the game's BSD, DNS, NIFM and LinkSol service interfaces.
- `net_iface.c` finds the LAN adapter. `bsd.c` uses it for the address the game sees and where LAN broadcasts go.
- `linksol.c` handles LinkSol sign-in and account integration. the launchers handle downloading its game patches.

this builds on Eden's networking design and service behavior from `lizzie/refactor-networking-12`, revision
`2014a5778273eef450bf3a48530d703750487a18`, mainly `src/core/internal_network/` and its sockets/NIFM services.
the adapted source keeps its Eden/yuzu notices. it's a C adaptation rather than a vendored copy of the C++ runtime.

host sockets stay nonblocking. a guest's blocking operation waits for readiness with its deadline, and cancellation
wakes those waits. guest descriptors refer to runtime-owned sockets, not raw host descriptors. the ABI tables in
`abi/*.inc` translate errors, flags, options and addresses between Horizon and the host.

local wireless (`net_ldn.c`) is separate from the game's native LAN mode. `ldn=lan` uses the ldn_mitm protocol over
UDP/TCP 11452. the inherited `ldn=room` option uses an Eden room through ENet, relaying local-wireless messages and
game UDP datagrams. that room support isn't what LinkSol uses, and it isn't required for a ZeroTier LAN setup.

with `network=0`, NIFM reports offline and the runtime permits loopback traffic and numeric/localhost resolution.
the blocked-host list is a resolver policy, not a firewall or a security sandbox.

## Testing the runtime

`network_stack`, `network_icmp`, `bsd_service`, `ldn_room` and `room_service` cover sockets, service replies,
cancellation and the inherited room protocol. LinkSol has service tests too. use the suites configured for your
platform, see [development](DEVELOPMENT.md).

passing those tests doesn't prove a real match works! actual LAN and LinkSol matches still need testing with other
players, especially when changing timing, socket behavior, or the battle transition.
