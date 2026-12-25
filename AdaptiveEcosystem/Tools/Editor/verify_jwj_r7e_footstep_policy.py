"""Drive real common player movement and GAS attack in the saved R7e footstep map."""
import json
from pathlib import Path
import re
import time
import traceback

import unreal as u

MAP = "/Game/JWJ/Maps/LV_JWJ_R7eDeerFootstepPolicy"
LEVEL = MAP.rsplit("/", 1)[-1]
COMMAND_LINE = u.SystemLibrary.get_command_line()
NETWORK = "-R7eNetwork" in COMMAND_LINE
CLOCK = "-R7eClock" in COMMAND_LINE
mode_match = re.search(r"-R7eMode=(\d)", COMMAND_LINE)
MODE = int(mode_match[1]) if mode_match else 2
SUFFIX = "Network" if NETWORK else "Clock" if CLOCK else str(MODE)
editor = u.get_editor_subsystem(u.UnrealEditorSubsystem)
levels = u.get_editor_subsystem(u.LevelEditorSubsystem)
assert levels.load_level(MAP), MAP
settings = u.get_default_object(u.load_class(None, "/Script/UnrealEd.LevelEditorPlaySettings"))
props = ("play_net_mode", "play_number_of_clients", "run_under_one_process")
previous = {key: settings.get_editor_property(key) for key in props}
net_type = type(previous["play_net_mode"])
settings.set_editor_property("play_net_mode", net_type.PIE_LISTEN_SERVER if NETWORK else net_type.PIE_STANDALONE)
settings.set_editor_property("play_number_of_clients", 2 if NETWORK else 1)
settings.set_editor_property("run_under_one_process", True)
u.SystemLibrary.execute_console_command(editor.get_editor_world(), f"eco.DeerFootsteps.PolicyMode {MODE}")
u.SystemLibrary.execute_console_command(editor.get_editor_world(), "eco.DeerFootsteps.Log 1")
u.SystemLibrary.execute_console_command(editor.get_editor_world(), "eco.V3Brain.Startup default")

saved = Path(u.Paths.convert_relative_path_to_full(u.Paths.project_saved_dir()))
log_arg = re.search(r'-abslog=(?:"([^"]+)"|(\S+))', COMMAND_LINE, re.IGNORECASE)
logfile = Path(log_arg[1] or log_arg[2]) if log_arg else saved / "Logs/AdaptiveEcosystem.log"
offset = logfile.stat().st_size if logfile.exists() else 0
out = saved / f"R7eFootsteps/PIE_{SUFFIX}.json"
cases = ([("A", "Far"), *[("A", "Walk")] * 6, ("A", "Remote"), ("A", "Run"), ("A", "Mixed"),
          *[("B", "Walk")] * 4, ("B", "Damage"), ("B", "Walk")]
         if MODE == 2 and not CLOCK else [("A", "Walk")])
attack = u.load_asset("/Game/Variant_Combat/Input/Actions/IA_ComboAttack")
state = {"index": 0, "deadline": time.monotonic() + 300., "cases": [], "receipts": [], "clock": []}
levels.editor_request_begin_play()


def issue(world, command):
    u.SystemLibrary.execute_console_command(world, command)


def log_tail():
    with logfile.open("rb") as log:
        log.seek(offset)
        return log.read().decode("utf-8", errors="replace")


def rows(world):
    result = []
    for key in u.EcoCreatureInspectionLibrary.get_authority_agent_ids(world):
        value = u.EcoCreatureInspectionLibrary.capture_agent(world, key)
        if isinstance(value, tuple):
            value = next((part for part in value if isinstance(part, str)), "")
        if value:
            result.append(json.loads(value))
    return result


def place(pawn, where):
    pawn.character_movement.stop_movement_immediately()
    pawn.set_actor_location(where, False, True)


def receipt(value):
    state["receipts"].append({"result": str(value.result), "target": value.target_stable_agent_id,
                              "applied": value.applied_damage, "hp": value.remaining_hp})


def quit_later(_):
    u.unregister_slate_post_tick_callback(quit_handle)
    u.SystemLibrary.quit_editor()


def finish(error=None):
    global quit_handle
    data = {key: state[key] for key in ("cases", "receipts", "clock", "host_agents", "client_agents") if key in state}
    summary = [line for line in log_tail().splitlines() if "[R7eFootstepHead]" in line or "[DeerFootsteps]" in line]
    data.update(error=error, mode=MODE, network=NETWORK, evidence=summary)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(data, indent=2), encoding="utf-8")
    u.log(f"R7E_FOOTSTEP_PIE_{'FAIL' if error else 'COMPLETE'} {SUFFIX} {error or ''}")
    u.unregister_slate_post_tick_callback(handle)
    levels.editor_request_end_play()
    for key, value in previous.items():
        settings.set_editor_property(key, value)
    quit_handle = u.register_slate_post_tick_callback(quit_later)


def multiplayer(world, pawn, now):
    client = state.get("client")
    remote_server = u.GameplayStatics.get_player_pawn(world, 1)
    if not remote_server:
        return
    if not client:
        for candidate in u.ObjectIterator(u.World):
            if "UEDPIE_" not in candidate.get_path_name() or LEVEL not in candidate.get_name():
                continue
            local = u.GameplayStatics.get_player_pawn(candidate, 0)
            if local and local.is_locally_controlled() and not local.has_authority():
                client = state["client"] = candidate
                break
    if not client:
        return
    remote = u.GameplayStatics.get_player_pawn(client, 0)
    if not remote:
        return
    if "network_start" not in state:
        live = [row for row in rows(world) if row.get("native_world_position")]
        if len(live) != 8:
            return
        origin = u.Vector(*live[0]["native_world_position"])
        place(pawn, origin + u.Vector(-280, 390, 98))
        place(remote_server, origin + u.Vector(-280, -440, 98))
        for player in (pawn, remote):
            player.get_component_by_class(u.EcoPlayerEcologyComponent).set_gait(u.EcoPlayerGait.WALK)
        state["host_agents"] = len(live)
        state["client_agents"] = len(u.EcoCreatureInspectionLibrary.get_authority_agent_ids(client))
        assert state["client_agents"] == 0
        state["network_start"] = now
    elapsed = now - state["network_start"]
    if .7 < elapsed < 2.5:
        pawn.add_movement_input(u.Vector(1, 0, 0), 1., False)
        remote.add_movement_input(u.Vector(1, 0, 0), 1., False)
    if elapsed > 8.:
        tail = log_tail()
        assert "Mode=2 Status=r7e_footstep@" in tail
        assert len(set(re.findall(r"Outcome Region=Footstep_A Source=(\S+)", tail))) >= 2
        assert "[R7eFootstepHead] Decision" in tail
        finish()


def check_clock(world, now):
    if "last_heard" not in state:
        tail = log_tail()
        heard = re.search(r"Outcome Region=Footstep_A .*?Result=Safe .*?LastHeard=(\d+\.\d+)", tail)
        assert heard, "No safe walk outcome for the decay check"
        state["last_heard"] = float(heard[1])
        u.GameplayStatics.set_global_time_dilation(world, 20.)
    days = (3, 6, 9)[len(state["clock"])]
    if now >= state["last_heard"] + days * 120. + .15:
        state["clock"].append(days)
        u.log(f"R7E_FOOTSTEP_CLOCK Day={days}")
        issue(world, "eco.DeerFootsteps.Dump")
        if days == 9:
            text = log_tail()
            for expected in (100, 50, 25):
                assert f"retention {expected}%" in text
            finish()


def standalone(world, pawn, now):
    bridge = pawn.get_component_by_class(u.EcoPlayerEcologyComponent)
    if "init" not in state:
        if len([row for row in rows(world) if row.get("native_world_position")]) != 8:
            return
        pawn.get_component_by_class(u.EcoMeleeHitComponent).on_damage_outcome.add_callable(receipt)
        issue(world, "eco.DeerFootsteps.Dump")
        state["init"] = True
    index = state["index"]
    if index >= len(cases):
        if CLOCK:
            check_clock(world, now)
            return
        tail = log_tail()
        if MODE == 2:
            assert "[R7eFootstepHead] Decision" in tail and "Mode=2 Status=r7e_footstep@" in tail
            assert re.search(r"Decision .*Walk=0\.0000 Run=0\.[0-9]*[1-9]", tail), "No run decision in PIE"
            assert any(item["applied"] > 0 for item in state["receipts"]), "GAS melee did not apply damage"
        elif MODE == 1:
            assert "Mode=1 Status=Fixed rules" in tail and "[DeerFootsteps] Reaction" in tail
        else:
            assert "Mode=0 Status=R7e only" in tail and "[R7eFootstepHead] Decision" not in tail
        finish()
        return
    region, kind = cases[index]
    center = -12500 if region == "A" else 12500
    if "start" not in state:
        live = [row for row in rows(world) if row.get("hp", 0) > 0 and row.get("native_world_position")
                and abs(row["native_world_position"][0] - center) < 6000]
        assert live, region
        sample = min(live, key=lambda row: abs(row["native_world_position"][1] - (3700 if kind == "Remote" else 0)))
        x, y, z = sample["native_world_position"]
        if kind == "Far":
            point = u.Vector(center - 600, -5500, 98)
        elif index == 1 and region == "A":
            point = u.Vector(x - 360, -331, 98)
        else:
            point = u.Vector(x - 290, y + 440, z + 98)
        place(pawn, point)
        bridge.set_gait(u.EcoPlayerGait.RUN if kind == "Run" else u.EcoPlayerGait.WALK)
        state.update(start=now, target=sample["stable_id"], away=False, attack_sent=False)
        state["cases"].append({"region": region, "kind": kind, "target": sample["stable_id"], "start": now})
        u.log(f"R7E_FOOTSTEP_CASE Index={index} Region={region} Kind={kind} Target={state['target']} At={now:.3f}")
    elapsed = now - state["start"]
    if elapsed < (1.6 if kind == "Damage" else 2.0):
        if kind == "Mixed" and elapsed > .9:
            bridge.set_gait(u.EcoPlayerGait.RUN)
        pawn.add_movement_input(u.Vector(1, 0, 0), 1., False)
    elif kind == "Damage" and elapsed < 3.35 and not any(hit["applied"] > 0 for hit in state["receipts"]):
        target = next((row for row in rows(world) if row["stable_id"] == state["target"]), None)
        if target and target.get("native_world_position"):
            place(pawn, u.Vector(*target["native_world_position"]) + u.Vector(-60, 0, 96))
            pawn.set_actor_rotation(u.Rotator(0, 0, 0), True)
            pawn.get_controller().set_control_rotation(u.Rotator(0, 0, 0))
        if not state["attack_sent"]:
            inputs = next(item for item in u.ObjectIterator(u.EnhancedInputLocalPlayerSubsystem)
                          if isinstance(item.get_outer(), u.LocalPlayer))
            inputs.inject_input_vector_for_action(attack, u.Vector(1, 0, 0), [], [])
            state["attack_sent"] = True
    elif not state["away"]:
        place(pawn, u.Vector(center, -5200, 98))
        state["away"] = True
    if elapsed >= (11.0 if kind == "Damage" else 7.0):
        issue(world, "eco.DeerFootsteps.Dump")
        state["index"] += 1
        del state["start"]


def tick(_):
    try:
        assert time.monotonic() < state["deadline"], "PIE timeout"
        world = editor.get_game_world()
        if not world:
            return
        pawn = u.GameplayStatics.get_player_pawn(world, 0)
        runtime = u.GameplayStatics.get_actor_of_class(world, u.EcoCreatureIntegrationSpawner)
        if not pawn or not pawn.has_authority() or not runtime or not runtime.is_runtime_ready():
            return
        now = u.GameplayStatics.get_time_seconds(world)
        if NETWORK:
            multiplayer(world, pawn, now)
        else:
            standalone(world, pawn, now)
    except Exception:
        finish(traceback.format_exc())


handle = u.register_slate_post_tick_callback(tick)
