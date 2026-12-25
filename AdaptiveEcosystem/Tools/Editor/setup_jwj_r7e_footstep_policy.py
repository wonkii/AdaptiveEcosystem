"""Duplicate the authored two-region map after the candidate passes its evaluation."""
import hashlib
import json
from pathlib import Path

import unreal as u

SOURCE = "/Game/JWJ/Maps/LV_JWJ_DeerFootstepHabituation"
TARGET = "/Game/JWJ/Maps/LV_JWJ_R7eDeerFootstepPolicy"
MODEL = "r7e_footstep_head.json"


def main():
    project = Path(u.Paths.convert_relative_path_to_full(u.Paths.project_dir()))
    gate = project / "Tools/R7eFootsteps/results/evaluation_summary.json"
    report = json.loads(gate.read_text(encoding="utf-8"))
    head = (project / "EcoBrains" / MODEL).read_bytes()
    assert report["passed"] and report["export_sha256"] == hashlib.sha256(head).hexdigest()
    levels = u.get_editor_subsystem(u.LevelEditorSubsystem)
    if u.EditorAssetLibrary.does_asset_exist(TARGET):
        assert levels.load_level(TARGET), TARGET
    else:
        assert levels.new_level_from_template(TARGET, SOURCE), TARGET
    actors = u.get_editor_subsystem(u.EditorActorSubsystem)
    spawners = [actor for actor in actors.get_all_level_actors() if isinstance(actor, u.EcoCreatureIntegrationSpawner)]
    assert len(spawners) == 1 and spawners[0].get_editor_property("enable_deer_footstep_habituation")
    spawners[0].modify()
    spawners[0].set_editor_property("deer_footstep_head_file", MODEL)
    assert levels.save_current_level(), TARGET
    u.log(f"R7E_FOOTSTEP_MAP_SAVED {TARGET} {MODEL}")


try:
    main()
finally:
    u.SystemLibrary.quit_editor()
