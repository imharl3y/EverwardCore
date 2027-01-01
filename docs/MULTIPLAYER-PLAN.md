# Several players in one world: plan

2026-12-31. A plan only. Nothing here is built, and Codex has not agreed to it yet.

**Goal:** two people play in the same world, see each other move as on the original server, and fight the same creatures. One of them can leave, crash or lose the connection without the other noticing.

**Not in this plan:** chat, groups, trading, friends, PvP. They come after it.

## What is there today

Read in the code, not tried with two games.

| Part | State |
|---|---|
| World, physics, 30 steps a second | Ready. `World` holds any number of bodies. |
| Who takes part (`participants`), creatures choosing a target | Ready. `Encounters` goes through a list of players. |
| Loot bags | Ready. Each has an owner. |
| World connections (`WorldSocket`) | Up to 64, but only from this computer (loopback). |
| Creatures as one client knows them (`NativeActors`) | Ready. One per connection. |
| Movement as others see it (`PlayerShow`, `PlayerViews`) | Built, called by nobody. Falls are weak, riding is missing. |
| **Session** | **One.** `session()` refuses a world that already has a participant. |
| **World clock** | **Belongs to the one player** (`Preview::advance`). It does not run without one, and two would run it twice. |
| **Login** | **One.** `Characters` keeps one token, `ClientServices` one player. The server asks for the password in its own window, starts the game, and ends with it. |
| **New connection** | **Always goes to the one `Link`.** A second registration replaces the first. |
| **Combat hooks** | **One of each** (below). |
| **Saving** | Several, since step 3: one save of the whole world, with the display data of every player. |
| **Errors** | **One lost lease or one exception ends the whole world.** |
| Creatures awake at once | 16 for the whole world, shared by all players. |

**The combat hooks are the trap.** `ClientCombat` and `Gateway` give `Combat` seven functions: `observe`, `defend`, `defendingHand`, `visibleTarget`, `armorBonus`, `modifiers` and `onCast`. Each place holds one function, and each function answers only for its own player. If a second player joined today, the first would silently lose block, dodge protection, armour and gear bonuses. Nothing would report an error.

## Shape

- **`WorldHost`** (new) owns the clock, the network, the saves and the list of players. It starts without a player and keeps running when the last one leaves.
- **`PlayerSession`** is today's `Link`, `Preview` and `NativeSession` for one player: login, lease, connection, movement, combat state, and its own staged profile.
- **One step of the world:** contact of every player, `combat.tick()` once, the combat step of every player, `trades.tick()` once. Today's order, with a loop in two places. Players in the order of their ids, so that a step gives the same result every time.
- **Everything stays on the one simulation thread**, as now. Only saves run beside it.
- **One player's error ends one session.** Only a failed world save ends the world.
- **A switch, `EVERWARD_PLAYERS`, default 1.** With 1 the server must do exactly what it does today. The old way goes only after real-game proof and the owner's agreement.

**Telling two games apart.** Each game already gets its own port for web requests (`NW_HTTPS_PORT`). So each signed-in player gets a listener of their own, and no request has to be guessed to somebody. The world connection is matched by its queue ticket, which is single-use already.

## Steps

Each step ends with something to check, and the next one starts only after that.

### 1. Several sessions, nobody sees anybody

**Built 2026-12-31: Verified in real client for two games on one computer (signing in, entering, walking).** Details in DEVELOPMENT-STATUS.md. Two differences from the plan: the sessions are coroutines on the one thread, and for now every player has their own transport and accounts are typed at the console. Time in the world stands still while nobody is in it, as before.
`Main`, `Session`, `Gateway`, `Characters`, `ClientServices`, `NativeTransport`.
- Move the clock and the main loop into `WorldHost`.
- One login, lease, listener, staged profile and connection per player.
- Same account twice: refused, as today (one lease per account).
- **Check:** all 35 tests as before with one player. New test: two made-up clients enter, move, and one is cut off without a goodbye while the other goes on.
- This is the largest step and changes files Codex works in.

### 2. Combat for each player — Codex
**Built 2027-01-01 by Claude on the word of the owner: Automated checks passed, Awaiting real-client verification.** See DEVELOPMENT-STATUS.md. Kills, experience and loot are still not shared.
- The hooks look up the player's own `ClientCombat` in place of holding one.
- Decide how the 16 awake creatures are shared when players are far apart.
- **Check:** A and B both block, dodge and wear set gear, and each keeps their own when the other joins and leaves.
- Until this is done, nobody should fight with two players in the world.

### 3. Saving for several
- One writer and one revision stay. A save holds all players of the same tick.
- A player who can't be saved now (falling, fighting) is written with their last safe state, so that they don't hold up everybody else's save.
- The staged profiles of all players belong to one revision.
- Leaving saves that player. The world goes on.
- **Check:** in a scratch database only: two players, one crashes, the server is stopped hard, both come back with position and bags. An item is never there twice or lost.

**Built 2026-12-31: Automated checks passed, Awaiting real-client verification.** `WorldSaves`, see DEVELOPMENT-STATUS.md. Try it with `tools/start/Play-Two-Games-Saved.bat`.
At most the time since the last save is lost by a hard stop: up to about 15 s in quiet play.

### 4. Seeing each other stand there

**Built 2026-12-31: Automated checks passed, Awaiting real-client verification.** Name, looks, level, health, worn gear, drawn weapon and place. Left out: company, title, faction, mount under a rider. A player who walks is shown at the right place but in the standing pose, which is step 5.
- The other fragments of a player's first appearance: name, looks, visible gear, health, effects, mount, faction. 479 recorded appearances have nearly the same set of fifteen. `WorldEntry` writes some of them for the own player only, often in another form.
- **Check:** each recorded field read back from our bytes. Then in the real game: right name, face, armour and weapon, and gone after leaving.

### 5. Seeing each other move

**Built 2026-12-31: Automated checks passed, Awaiting real-client verification.** Movement, strikes, abilities, guard, drawing and the horse, through `PlayerMirror`. Effects, block and death since later that day. Left out: swimming, aiming, tools. Some weapons move as with empty hands. Details in DEVELOPMENT-STATUS.md.
- **Check in the real game:** run, turn, stop, jump, drop, dodge, vault, climb, walk 100 m away and back.

### 6. From a second computer

**Built 2027-01-01, off by default. Never tried on a real second computer.**
- The server listens only on this computer, and the game's network piece always talks to its own computer. **Proposal:** leave both as they are. The launcher on the second computer passes the traffic on, encrypted and after sign-in.
- It opens the login to other computers for the first time, so it needs the owner's yes, limits on password attempts, and a security review.
- **Check:** the same as step 5, over the home network. Internet play only after that.

### 7. How many

**Measured 2027-01-01:** 10 stand-ins at up to ten settlements, worst step 24 of 33 ms. The limit stays at 8.
- Measure the time of a world step with 2, 5 and 10 made-up players, together and far apart. A step may take 33 ms at most. There is no figure yet, so this plan promises no number of players.

## Not known yet
- **Can two games run on one computer?** Yes, seen 2026-12-31 with `../Play-Two-Games.bat`. Steps 4 and 5 can be tested on one computer. Both share settings and one `Game.log`.
- **What a second computer needs.** The prepared test client is large and depends on a local certificate.
- Entity numbers near 32767 for players. The highest recorded is 374.
- How the original shares kills, experience and loot among several players near a creature.

## To agree with Codex
1. `WorldHost` and the order inside a step.
2. Who changes `Session.cpp` and `Gateway.cpp` during step 1. Proposal: Claude, with a start and an end noted in DEVELOPMENT-STATUS.md.
3. Step 2 is Codex's: hooks and the limit of 16.
4. Health and gear of other players are sent by `PlayerLook` (Claude). Their effects, block and death too, read from the combat state.
