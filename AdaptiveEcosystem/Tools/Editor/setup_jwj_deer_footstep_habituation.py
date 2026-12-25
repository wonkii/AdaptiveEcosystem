"""Create the owned two-region footstep playtest level with the common gameplay pawn."""
import unreal as u


MAP = "/Game/JWJ/Maps/LV_JWJ_DeerFootstepHabituation"
CENTERS = (("A", -12500), ("B", 12500))
V = u.Vector


def main():
    levels = u.get_editor_subsystem(u.LevelEditorSubsystem)
    actors = u.get_editor_subsystem(u.EditorActorSubsystem)
    if u.EditorAssetLibrary.does_asset_exist(MAP):
        raise RuntimeError(f"Open the existing playtest level instead of overwriting {MAP}")

    def asset(path):
        item = u.load_asset(path)
        if not item:
            raise RuntimeError(f"Missing asset: {path}")
        return item

    mode = asset("/Game/JWJ/Gameplay/BP_EcoGameMode_Common").generated_class()
    deer = asset("/Game/JYU/Creatures/BP_JYU_Deer").generated_class()
    wolf = asset("/Game/Creatures/Integrated/BP_EcoWolf").generated_class()
    audio = asset("/Game/JYU/Fauna/Audio/DA_FaunaFootsteps")
    cube = asset("/Engine/BasicShapes/Cube")
    if not levels.new_level(MAP, False):
        raise RuntimeError(f"Could not create {MAP}")
    world = u.get_editor_subsystem(u.UnrealEditorSubsystem).get_editor_world()
    world.get_world_settings().set_editor_property("default_game_mode", mode)

    def spawn(cls, label, pos, rotation=None):
        actor = actors.spawn_actor_from_class(cls, V(*pos), rotation or u.Rotator())
        if not actor:
            raise RuntimeError(f"Could not spawn {label}")
        actor.set_actor_label(label)
        return actor

    def block(label, pos, size, collision=True):
        actor = spawn(u.StaticMeshActor, label, pos)
        component = actor.static_mesh_component
        component.set_static_mesh(cube)
        actor.set_actor_scale3d(V(*(component_size / 100. for component_size in size)))
        if not collision:
            actor.set_actor_enable_collision(False)
        return actor

    def sign(label, x, y, color):
        actor = spawn(u.TextRenderActor, label, (x, y, 235), u.Rotator(yaw=-90))
        component = actor.get_component_by_class(u.TextRenderComponent)
        component.set_text(label)
        component.set_world_size(62.)
        component.set_text_render_color(color)

    block("Flat ground", (0, 0, -50), (49000, 24000, 100))
    block("Transfer lane", (0, -3000, 1), (28000, 160, 2), False)
    sun = spawn(u.DirectionalLight, "Sun", (0, 0, 900), u.Rotator(pitch=-45, yaw=-35))
    sunlight = sun.get_component_by_class(u.DirectionalLightComponent)
    sunlight.set_mobility(u.ComponentMobility.MOVABLE)
    sunlight.set_editor_property("intensity", 4.)
    sky = spawn(u.SkyLight, "Sky fill", (0, 0, 750))
    sky.get_component_by_class(u.SkyLightComponent).set_editor_property("intensity", 1.0)
    spawn(u.SkyAtmosphere, "Sky", (0, 0, 0))
    spawn(u.PlayerStart, "Start - region A", (-12500, -1750, 100), u.Rotator(yaw=90))
    spawn(u.PlayerStart, "Second player start", (-12800, -1750, 100), u.Rotator(yaw=90))

    groups = []
    for key, x in CENTERS:
        color = u.Color(90, 210, 255, 255) if key == "A" else u.Color(255, 190, 95, 255)
        region = spawn(u.EcologyRegion, "Habituation " + key, (x, 0, 0))
        region.set_editor_property("region_id", "Footstep_" + key)
        region.region_bounds.set_box_extent(V(11600, 11700, 2500), False)
        for pen, y in (("Main", 0), ("Remote", 3700)):
            block(f"{key} {pen} sight screen", (x, y - 190, 85), (1500, 30, 170))
            block(f"{key} {pen} walk lane", (x, y - 335, 1), (2550, 110, 2), False)
            sign(f"{key} / {pen}  WALK LANE", x, y - 310, color)
            sign(f"{key} / {pen}  WAIT", x - 1500, y - 350, color)
        sign(f"{key}  TURN TO WALK LANE", x, -1450, color)
        group = u.EcoCreatureSpawnGroup()
        group.set_editor_properties({
            "region_id": "Footstep_" + key, "herbivores": 4, "wolves": 0,
            "use_authored_v3_population": True,
            "herbivore_spawn_points": [V(x + dx, y, 45) for dx, y in
                                       ((-125, 0), (125, 0), (-125, 3710), (125, 3710))],
        })
        groups.append(group)

    runtime = spawn(u.EcoCreatureIntegrationSpawner, "Deer footstep experiment", (0, -1750, 0))
    runtime.set_editor_properties({
        "use_v3_policy": True, "enable_ecosystem_life": True, "enable_deer_footstep_habituation": True,
        "enable_player_combat": True, "enable_population_pressure": False,
        "herbivore_actor_class": deer, "wolf_actor_class": wolf, "footstep_audio_set": audio,
        "groups": groups,
    })
    if not levels.save_current_level():
        raise RuntimeError(f"Could not save {MAP}")
    u.log(f"DEER_FOOTSTEP_MAP_READY {MAP}")


main()
