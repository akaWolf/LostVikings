# Curated gameplay scenarios

Each scenario is a recorded `.inp` replay that exercises a specific code path.
Recording must be done by a human (you can't script the play itself); replay +
verification is automated via `tests/scenarios.sh` under `vikings_headless`.

## Recording workflow

```sh
make -j$(nproc)                       # default build (orig + v2 mirror)
# DATA.DAT must be in the repo root.
./tests/record.sh <name> [frames]     # play the scenario, then quit (Alt+X)
```

`record.sh` writes:
- `tests/replays/<name>.inp`     — the frame-based input log
- `tests/replays/<name>.frames`  — frame budget (last event + 120) for scenarios.sh

Then verify it replays clean:

```sh
TEST=1 HEADLESS=1 RELEASE=1 make -j$(nproc)
./tests/scenarios.sh                  # runs every replays/*.inp, reports PASS/FAIL
```

A scenario PASSES when the headless replay produces no orig↔v2 divergence
(the places the two come to, their worlds there, the script machines' instructions,
the effects, the sound driver's stream, the picture — `tests/README.md`).

## Scenarios to record

Aim for short, single-purpose runs (~10-60 s each). Keep them deterministic:
avoid timing-dependent randomness where possible.

| Name             | What to do | Exercises |
| --- | --- | --- |
| `level0_walk`    | Walk Erik left/right across the first screen of the opening level | tile scroll, sprite render, camera |
| `viking_switch`  | Press 1, 2, 3 to cycle the active Viking a few times | sub_10138 switch path, HUD portrait/selector |
| `pause`          | Open pause with F10, move the cursor, close with F10/Esc | sub_11ba5 pause loop, HUD selector blink |
| `inventory`      | Tab to open inventory, navigate items, pick one up, exit | sub_11cbb item nav, ds:0x441-44B, sub_120d1 |
| `dialog`         | Trigger an in-level dialog box, scroll through it, dismiss | sub_104a1 text loop, glyph render, scroll |
| `jump_fall`      | Jump and fall with Erik a few times | gravity, collision (sub_15972 / sub_13d68) |
| `item_use`       | Use a Viking-specific item / action (D, action button) | per-character action handlers |
| `level_transition` | Reach a level exit so the game transitions to the next level | sub_115d2 transition, 3 sub-frames, page flips |

Add more as new code paths land. One scenario per behavior keeps a FAIL
pointing at a single suspect area.

## Notes

- Recording happens in **test mode**, which runs orig + v2 in lockstep at
  ~9-18 fps. The `.inp` timestamps are frame numbers (the engine's `game_frame`),
  not wall-clock, so the replay reproduces identically under headless.
- If a scenario needs the debug cheats (F4/F5/F6) record with
  `./vikings --debug --record-input=...` directly (record.sh keeps it simple
  without --debug).
- `.inp` files are tiny text (action names + frame numbers) — commit them.

## synth_inventory (6216 frames, user-recorded 2026-08-05)
M5 закрытие (VERIFICATION_GAPS_ANALYSIS): mode-0-ветки sub_11cbb с РЕАЛЬНЫМ
предметом — недостижимо синтетикой (стартовый инвентарь пуст). Запись:
level 1, подбор предмета, TAB-инвентарь: стрелки по слотам (вкл. «в упор»),
Action на предмете и пустом слоте, Exit, повторный вход. 55 транзишн-кадров.
Первый прогон: 0 расхождений по всем датчикам.

## synth_sound_keys (4500 frames, scripted)
The original's sound hotkeys on the first level: ALT held from frame 3800, S and M tapped for one
frame each — effects off (3810), on (3900), music off (4000), on (4100: sub_176bd starts the track
again), effects off (4200). sub_108c8's two XORs, the stop of the occupied slots and the restart
run in both worlds; no other replay presses these keys, and the function's unit is skipped (its
oracle was the removed SDL channel). The end state carries ds:0304h = 1.

## synth_sound_keys_held (4400 frames, scripted)
The same two hotkeys held down, with the keyboard's typematic repeat (`KR`) and a key that is down
before ALT. sub_108c8 clears the key's byte after it has switched and the keyboard interrupt sets it
again only at the next make code: S held for 40 frames switches the effects once (3810), S held with
one repeat twice (3900, 3920), M held without ALT does nothing (4010) and switches the music once
when ALT comes for a frame (4050). The port's keyboard used to fill the byte from the key's state
before every read — a held key switched at every frame. The end state carries ds:0304h = 1 and
ds:0302h = 1.

## synth_quit_yes (4500 frames, scripted)
The question whether to give up, asked by F10 (sub_10350, sub_103CA) and answered with yes: the cursor goes to
"yes" at frame 4150, Return leaves for DOS through loc_10E35 at 4201. The run ends there, before its budget, and
the end state is the one the program leaves: the driver shut down (sub_1754C), the VGA's flag ds:92FFh at 0, and
the shade of the palette still on — sub_14590 takes it back behind the other answer only.

## synth_giveup_yes (4600 frames, scripted)
The same question asked by Esc (sub_1041C, sub_1047C) on the first level and answered with yes at frame 4050: flag
2 of ds:334h, which the next look of sub_10138 at the flags answers with the load of level 25h, the shore. The run
goes on there to its budget. No other replay answers it with yes.
