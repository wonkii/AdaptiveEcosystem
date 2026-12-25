"""Train and verify the R7e footstep head. Run from the Unreal project directory."""
import argparse
import base64
import csv
import ctypes as c
import hashlib
import itertools
import json
import platform
from pathlib import Path
import random

import numpy as np
import torch
from torch import nn

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
PARENT_NAME = "v3_r7_g995_s1_20m"
PARENT_HASH = "40d8710d5cb5ed80081b2c6651458cfb545e42418e4193ffbd31ca70c92999c9"
CONTRACT = "0xad7bad5e1acaf071"
INPUTS = ["walk_signal", "run_signal", "cue_age_norm", "region_walk_risk"]
ACTIONS = ["Continue", "Alert", "RetreatShort", "RetreatLong"]
F = c.POINTER(c.c_float)
D = c.POINTER(c.c_double)


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def write_json(path, data):
    path.write_text(json.dumps(data, indent=2, allow_nan=False) + "\n", encoding="utf-8")


class Scenario(c.Structure):
    _fields_ = [(n, c.c_double) for n in "distance lateral gain weather age energy heading reach follow".split()] + [
        (n, c.c_int) for n in "gait attack occluded seed wolf".split()]


class Outcome(c.Structure):
    _fields_ = [(n, c.c_double) for n in "food move damage death reward retreat hp x y energy".split()] + [
        (n, c.c_int) for n in "steps request executed heard_walk heard_run blocked".split()] + [
        ("parent", c.c_float * 24), ("hearing", c.c_float * 4)]


def layers_of(model):
    return b"".join(p.detach().numpy().astype("<f4", copy=False).tobytes() for p in model.parameters())


def restore_layers(model, raw):
    with torch.no_grad():
        flat = np.frombuffer(raw, "<f4").copy()
        offset = 0
        for parameter in model.parameters():
            end = offset + parameter.numel()
            parameter.copy_(torch.from_numpy(flat[offset:end]).reshape(parameter.shape))
            offset = end
        assert offset == flat.size and np.isfinite(flat).all()


def load_parent():
    paths = [ROOT / "EcoBrains" / f"{PARENT_NAME}.json",
             ROOT.parent / "herbivore_rl/results/v3/r7e/brains" / f"{PARENT_NAME}.json"]
    source_hashes = {}
    for path in paths:
        raw = path.read_bytes()
        source_hashes[str(path.relative_to(ROOT.parent))] = sha(raw)
        parent = json.loads(raw)
        weights = b"".join(base64.b64decode(layer[field], validate=True) for layer in parent["layers"]
                           for field in ["w_f32le_b64", "b_f32le_b64"])
        assert sha(weights) == parent["weights_sha256"] == PARENT_HASH
        assert parent["contract_hash"] == CONTRACT
        assert parent["id"] == f"{PARENT_NAME}@{PARENT_HASH[:8]}"
        assert parent["mask_version"] == 5
        assert [(layer["in"], layer["out"]) for layer in parent["layers"]] == [(24, 64), (64, 64), (64, 5)]
    model = nn.Sequential(nn.Linear(24, 64), nn.Tanh(), nn.Linear(64, 64), nn.Tanh(), nn.Linear(64, 5))
    restore_layers(model, weights)
    model.requires_grad_(False)
    with torch.no_grad():
        golden = parent["golden"]
        cases = golden["cases"]
        logits = model(torch.tensor([case["obs"] for case in cases]))
        masks = torch.tensor([case["mask"] for case in cases], dtype=torch.bool)
        reference = torch.tensor([case["logits"] for case in cases])
        error = float((logits - reference).abs().max())
        assert error <= golden["logit_tolerance"]
        assert logits.masked_fill(~masks, -1e9).argmax(-1).tolist() == [case["action"] for case in cases]
    return model, weights, parent, {"json_sha256": source_hashes, "weights_sha256": sha(weights),
                                     "golden_cases": len(cases), "golden_logit_error": error}


class Native:
    def __init__(self, path, weights, config):
        lib = c.CDLL(str(path.resolve()))
        lib.CreateEncounter.argtypes = [F]
        lib.CreateEncounter.restype = c.c_void_p
        lib.DeleteEncounter.argtypes = [c.c_void_p]
        lib.DeleteEncounter.restype = None
        lib.ResetEncounter.argtypes = [c.c_void_p, c.POINTER(Scenario), c.c_double]
        lib.ResetEncounter.restype = None
        lib.AdvanceEncounter.argtypes = [c.c_void_p, c.c_int, D, c.c_double, c.c_int, c.POINTER(Outcome)]
        lib.AdvanceEncounter.restype = c.c_int
        lib.GoldenHead.argtypes = [F, F, F, F, F, F]
        lib.GoldenHead.restype = c.c_int
        self.lib = lib
        self.weights = (c.c_float * (len(weights) // 4)).from_buffer_copy(weights)
        self.reward = (c.c_double * 4)(*[config["reward"][k] for k in ("food", "move", "hp_fraction", "death")])
        self.gamma = config["gamma"]

    def encounter(self):
        return self.lib.CreateEncounter(self.weights)

    def advance(self, env, action=0, hook=True):
        outcome = Outcome()
        state = self.lib.AdvanceEncounter(env, action, self.reward, self.gamma, hook, c.byref(outcome))
        return state, outcome

    def reset(self, env, scenario, risk):
        self.lib.ResetEncounter(env, c.byref(scenario), risk)
        return self.advance(env)


def scenario(rng, gait, attack, *, standard=False, special=None):
    distance = rng.uniform(435, 765)
    lateral = rng.uniform(-40, 40) if attack else rng.uniform(310, 490)
    values = Scenario(distance, lateral, rng.uniform(.67, 1.23), rng.uniform(.82, 1.13),
                      rng.uniform(0, .32), rng.uniform(.36, .66), rng.uniform(-.35, .35),
                      rng.uniform(280, 350), rng.uniform(.06, .35), gait, attack, 0, 0, 0)
    # Simulation seeds live outside the original R7/R9 training and judge ranges.
    values.seed = int(rng.integers(6200000, 7000000))
    if not standard and not attack:
        values.occluded = int(rng.random() < .22)
    if special == "far":
        values.lateral = 2900
    elif special == "wall":
        values.gain = .10
        values.occluded = 1
    elif special == "wolf":
        values.wolf = 1
    return values


def update_risk(risk, applied_damage, walk, run):
    return risk + .32 * (float(applied_damage > 0) - risk) if walk and not run else risk


def features(parent, outcomes):
    obs = torch.tensor([list(out.parent) for out in outcomes], dtype=torch.float32)
    hearing = torch.tensor([list(out.hearing) for out in outcomes], dtype=torch.float32)
    with torch.no_grad():
        return torch.cat((parent[:-1](obs), hearing), dim=-1)


def make_heads(seed):
    torch.manual_seed(seed)
    actor = nn.Sequential(nn.Linear(68, 32), nn.Tanh(), nn.Linear(32, 4))
    critic = nn.Sequential(nn.Linear(68, 32), nn.Tanh(), nn.Linear(32, 1))
    for head in (actor, critic):
        nn.init.orthogonal_(head[0].weight, gain=1.0)
        nn.init.zeros_(head[0].bias)
        nn.init.orthogonal_(head[2].weight, gain=.04)
        nn.init.zeros_(head[2].bias)
    with torch.no_grad():
        actor[2].bias[0] = .15
    return actor, critic


def play(native, parent, env, fixture, risk, policy):
    state, out = native.reset(env, fixture, risk)
    metric = {name: float(getattr(out, name)) for name in ("food", "move", "damage", "death", "retreat")}
    actions = []
    while state == 1:
        if callable(policy):
            action = policy(features(parent, [out]))
        else:
            action = policy
        actions.append(action)
        state, out = native.advance(env, action)
        for name in ("food", "move", "damage", "death"):
            metric[name] += float(getattr(out, name))
        metric["retreat"] = max(metric["retreat"], out.retreat)
    return dict(metric, walk=out.heard_walk, run=out.heard_run, actions=actions, request=out.request,
                outcome=state, hit=float(metric["damage"] > 0.))


def paired_ci(a, b, seed):
    delta = np.asarray(a) - np.asarray(b)
    rng = np.random.default_rng(seed)
    sampled = rng.choice(delta, size=(2000, len(delta)), replace=True).mean(axis=1)
    return {"mean": float(delta.mean()), "ci95": np.quantile(sampled, [.025, .975]).tolist(), "pairs": len(delta)}


def evaluate(native, parent, policies, seed, count, detailed):
    rng = np.random.default_rng(seed)
    env = native.encounter()
    groups = {key: [] for key in policies}
    for _ in range(count):
        safe = scenario(rng, 1, False, standard=True)
        danger = [scenario(rng, gait, True, standard=True) for gait in (1, 2)]
        run_safe = scenario(rng, 2, False, standard=True)
        for key, policy in policies.items():
            first = play(native, parent, env, safe, .72, policy)
            risk = .72
            for _visit in range(5):
                outcome = first if _visit == 0 else play(native, parent, env, safe, risk, policy)
                risk = update_risk(risk, outcome["damage"], outcome["walk"], outcome["run"])
            sixth = play(native, parent, env, safe, risk, policy)
            walk_attack, run_attack = [play(native, parent, env, fixture, .72 if fixture.gait == 1 else risk, policy)
                                       for fixture in danger]
            run_pass = play(native, parent, env, run_safe, risk, policy)
            groups[key].append([first, sixth, walk_attack, run_attack, run_pass])
    native.lib.DeleteEncounter(env)
    names = ("first_walk", "sixth_walk", "walk_attack", "run_attack", "run_safe")
    means = {}
    for key, rows in groups.items():
        means[key] = {}
        for index, name in enumerate(names):
            selected = [row[index] for row in rows]
            mean = {field: float(np.mean([x[field] for x in selected]))
                    for field in ("food", "retreat", "damage", "death", "hit")}
            mean["actions"] = np.bincount([row["actions"][0] for row in selected if row["actions"]],
                                         minlength=5).tolist()
            means[key][name] = mean
    if not detailed:
        return means

    def vals(policy, index, field):
        return [row[index][field] for row in groups[policy]]

    def attack(policy):
        return (np.asarray(vals(policy, 2, "damage")) + vals(policy, 3, "damage")) / 2.

    def swaps(policy):
        return np.array([np.mean([a["actions"] != b["actions"] for a, b in zip(xs, ys)])
                         for xs, ys in zip(groups["trained"], groups[policy])])

    effects = {
        "safe_retreat_drop_cm": paired_ci(vals("trained", 0, "retreat"), vals("trained", 1, "retreat"), seed),
        "safe_food_recovery": paired_ci(vals("trained", 1, "food"), vals("trained", 0, "food"), seed),
        "attack_hp_reduction": paired_ci(attack("r7e"), attack("trained"), seed),
        "safe_food_gain_over_long": paired_ci(vals("trained", 1, "food"), vals("long", 1, "food"), seed),
        "swapped_action_rate": paired_ci(swaps("swapped"), np.zeros(count), seed),
        "removed_action_rate": paired_ci(swaps("removed"), np.zeros(count), seed),
        "hp_gain_over_rule": paired_ci(attack("rule"), attack("trained"), seed),
        "safe_food_gain_over_rule": paired_ci(vals("trained", 1, "food"), vals("rule", 1, "food"), seed),
    }
    return {"means": means, "effects": effects, "rows": groups}


def policy_of(actor, variant=None):
    @torch.no_grad()
    def choose(x):
        if variant == "swapped":
            x = x.clone()
            x[:, 64:66] = x[:, [65, 64]]
        elif variant == "removed":
            x = x.clone()
            x[:, 64:66] = 0
        return int(actor(x).argmax(-1).item())
    return choose


def verify_world(native, parent, conf, output):
    rng = np.random.default_rng(conf["calibration_seed"])
    env = native.encounter()
    quiet = []
    for wolf in (0, 1):
        fixture = scenario(rng, 0, False)
        fixture.wolf = wolf
        results = []
        for enabled in (False, True):
            native.lib.ResetEncounter(env, c.byref(fixture), .72)
            status, result = native.advance(env, hook=enabled)
            results.append((status, *[getattr(result, key) for key in
                                      ("request", "executed", "x", "y", "energy", "food", "steps")]))
        assert results[0] == results[1]
        quiet.append({"wolf": wolf, "result": results[1]})
    edge_cases = {}
    for case in ["far", "wall", "wolf", "mixed"]:
        fixture = scenario(rng, 3 if case == "mixed" else 1, False, special=case)
        if case == "mixed":
            fixture.distance, fixture.lateral, fixture.gain = 480., 340., 1.
        result = play(native, parent, env, fixture, .72, 1)
        assert len(result["actions"]) == (2 if case == "mixed" else 0), (case, result)
        edge_cases[case] = result
    pilot = evaluate(native, parent, {name: i for i, name in enumerate(ACTIONS)},
                     conf["calibration_seed"], 96, False)
    assert pilot["RetreatLong"]["first_walk"]["retreat"] > pilot["RetreatShort"]["first_walk"]["retreat"] + 120.
    assert pilot["Continue"]["first_walk"]["food"] > pilot["RetreatLong"]["first_walk"]["food"]
    assert pilot["Continue"]["walk_attack"]["damage"] > pilot["RetreatLong"]["walk_attack"]["damage"]
    native.lib.DeleteEncounter(env)
    record = {"silent_parity": quiet, "edge_cases": edge_cases, "pilot": pilot}
    write_json(output / "calibration.json", record)
    print("Calibration:", {key: (round(arm["first_walk"]["food"], 4), round(arm["first_walk"]["retreat"], 1),
                                 round(arm["walk_attack"]["damage"], 1), round(arm["run_attack"]["damage"], 1))
                           for key, arm in pilot.items()}, flush=True)


def collect(parent, native, actor, critic, config, envs, rngs, memories, visits, counts):
    records = []
    target = config["rollout_decisions"]
    while len(records) < target:
        active = []
        for index, env in enumerate(envs):
            rng = rngs[index]
            visit = visits[index]
            risky_region = (visit // 24 + index) % 2
            if visit % 24 == 0:
                memories[index] = [.72, .72]
                # Before the focal animal's visit, other animals may have heard safe
                # passes. Establish that shared history by replaying real outcomes.
                for _ in range(int(rng.integers(3, 7))):
                    safe_region = 1 - risky_region
                    history = scenario(rng, 1, False, standard=True)
                    state, past = native.reset(env, history, memories[index][safe_region])
                    if state == 1:
                        state, past = native.advance(env, 0)
                    memories[index][safe_region] = update_risk(
                        memories[index][safe_region], past.damage, past.heard_walk, past.heard_run)
            region = risky_region if rng.random() < .42 else 1 - risky_region
            gait = int(rng.choice([1, 2, 3], p=[.63, .29, .08]))
            attack_probability = .95 if region == risky_region else (.02 if gait == 1 else .70)
            attack = rng.random() < attack_probability
            fixture = scenario(rng, gait, attack)
            if attack and gait == 1 and region == risky_region and rng.random() < .34:
                # A rushed strike is often in reach before the orientation finishes. Such
                # past hits remain possible even when the present deer usually avoids attacks.
                fixture.distance = rng.uniform(290., 375.)
                fixture.follow = rng.uniform(-.19, -.09)
            risk = memories[index][region]
            state, out = native.reset(env, fixture, risk)
            visits[index] += 1
            if state == 1:
                active.append((index, region, out, float(out.damage), []))
            else:
                memories[index][region] = update_risk(risk, out.damage, out.heard_walk, out.heard_run)
        while active:
            xs = features(parent, [entry[2] for entry in active])
            with torch.no_grad():
                distribution = torch.distributions.Categorical(logits=actor(xs))
                actions = distribution.sample()
                probabilities = distribution.log_prob(actions)
                values = critic(xs).flatten()
            following = []
            for row, (index, region, cue, damage, transitions) in enumerate(active):
                action = int(actions[row])
                counts[int(cue.hearing[1] > 0), action] += 1
                state, out = native.advance(envs[index], action)
                damage += out.damage
                transitions.append((xs[row], action, probabilities[row], float(values[row]), out.reward, out.steps))
                if state == 1:
                    following.append((index, region, out, damage, transitions))
                    continue
                risk = memories[index][region]
                memories[index][region] = update_risk(risk, damage, out.heard_walk, out.heard_run)
                with torch.no_grad():
                    next_value = float(critic(features(parent, [out])).item()) if state == 2 else 0.
                gae = 0.
                for x, act, logp, value, reward, steps in reversed(transitions):
                    discount = config["gamma"] ** steps
                    delta = reward + discount * next_value - value
                    gae = delta + discount * config["gae_lambda"] * gae
                    records.append((x, act, logp, gae, value + gae))
                    next_value = value
            active = following
    return records


def optimize(actor, critic, optimizer, config, records):
    x, action, old_logp, adv, returns = zip(*records)
    x, action, old_logp = torch.stack(x), torch.tensor(action), torch.stack(old_logp)
    adv, returns = torch.tensor(adv), torch.tensor(returns)
    adv = (adv - adv.mean()) / (adv.std(unbiased=False) + 1e-8)
    last = None
    for _ in range(config["epochs"]):
        for batch in torch.randperm(len(records)).split(config["minibatch"]):
            dist = torch.distributions.Categorical(logits=actor(x[batch]))
            ratio = (dist.log_prob(action[batch]) - old_logp[batch]).exp()
            clipped = ratio.clamp(1. - config["clip"], 1. + config["clip"])
            policy_loss = -torch.minimum(ratio * adv[batch], clipped * adv[batch]).mean()
            value_loss = (critic(x[batch]).flatten() - returns[batch]).square().mean()
            last = policy_loss + .5 * value_loss - config["entropy"] * dist.entropy().mean()
            if not torch.isfinite(last):
                raise FloatingPointError("Nonfinite PPO loss")
            optimizer.zero_grad(set_to_none=True)
            last.backward()
            nn.utils.clip_grad_norm_(itertools.chain(actor.parameters(), critic.parameters()), .5)
            optimizer.step()
    return float(last.detach())


def checkpoint(path, saved):
    temporary = path.with_suffix(".tmp")
    torch.save(saved, temporary)
    temporary.replace(path)


def train_seed(native, parent, config, output, seed, budget, resume):
    actor, critic = make_heads(seed)
    parameters = [*actor.parameters(), *critic.parameters()]
    optimizer = torch.optim.Adam(parameters, lr=config["learning_rate"])
    assert not ({id(p) for p in parent.parameters()} & {id(p) for p in parameters})
    assert not any(p.requires_grad for p in parent.parameters())
    initial = sha(layers_of(actor))
    rngs = [np.random.default_rng(s) for s in np.random.SeedSequence(seed).spawn(config["worlds"])]
    envs = [native.encounter() for _ in rngs]
    memories, visits = [[.72, .72] for _ in rngs], [0] * len(rngs)
    counts = np.zeros((2, 4), dtype=np.int64)
    progress = 0
    latest = output / f"{seed}_latest.pt"
    best = output / f"{seed}_selected.pt"
    best_score = -float("inf")
    curve = output / f"{seed}_curve.csv"
    if resume and latest.exists():
        saved = torch.load(latest, map_location="cpu")
        assert saved["parent_sha256"] == PARENT_HASH and saved["config"] == config and saved["seed"] == seed
        actor.load_state_dict(saved["actor"])
        critic.load_state_dict(saved["critic"])
        optimizer.load_state_dict(saved["optimizer"])
        torch.set_rng_state(saved["torch_rng"])
        for rng, bit_state in zip(rngs, saved["physics_rng"]):
            rng.bit_generator.state = bit_state
        memories, visits, counts = saved["memories"], saved["visits"], saved["counts"]
        progress, best_score = saved["decisions"], saved["best_score"]
        assert sha(layers_of(actor)) == saved["actor_sha256"]
        print("Resume", seed, progress, flush=True)
    if progress == 0:
        curve.write_text("decisions,loss,score,first_cm,sixth_cm,first_food,sixth_food,walk_hp,run_hp\n")
    while progress < budget:
        samples = collect(parent, native, actor, critic, config, envs, rngs, memories, visits, counts)
        loss = optimize(actor, critic, optimizer, config, samples)
        previous, progress = progress, progress + len(samples)
        assert sha(layers_of(parent)) == PARENT_HASH
        assert sha(layers_of(actor)) != initial and counts.min() > 0
        if previous and progress < budget and progress // config["validate_every"] == previous // config["validate_every"]:
            continue
        outcome = evaluate(native, parent, {"trained": policy_of(actor)}, config["validation_seed"],
                           config["validation_pairs"], False)["trained"]
        first, sixth = outcome["first_walk"], outcome["sixth_walk"]
        walk, run = outcome["walk_attack"]["damage"], outcome["run_attack"]["damage"]
        drop = first["retreat"] - sixth["retreat"]
        recovery = sixth["food"] - first["food"]
        # Strong preference for a meaningful safe adaptation, then minimize injury and excess food loss.
        score = min(1., drop / 130.) + min(1., recovery / .028) + 7. * sixth["food"] - (walk + run) / 32.
        saved = dict(actor=actor.state_dict(), critic=critic.state_dict(), optimizer=optimizer.state_dict(),
                     torch_rng=torch.get_rng_state(), physics_rng=[rng.bit_generator.state for rng in rngs],
                     memories=memories, visits=visits, decisions=progress, counts=counts, config=config, seed=seed,
                     parent_sha256=PARENT_HASH, actor_sha256=sha(layers_of(actor)), initial_sha256=initial,
                     selection_score=score, best_score=max(best_score, score))
        if score > best_score:
            checkpoint(best, saved)
            best_score = score
        checkpoint(latest, saved)
        with curve.open("a", newline="") as handle:
            csv.writer(handle, lineterminator="\n").writerow(
                [progress, loss, score, first["retreat"], sixth["retreat"], first["food"], sixth["food"], walk, run])
        print(seed, progress, "loss", round(loss, 4), "score", round(score, 4), "cm", round(first["retreat"]),
              round(sixth["retreat"]), "hp", round(walk, 1), round(run, 1), flush=True)
    for env in envs:
        native.lib.DeleteEncounter(env)
    return best


def export(native, parent, meta, actor, saved, checkpoint_path, output):
    raw = layers_of(actor)
    digest = sha(raw)
    encoded = base64.b64encode(raw).decode("ascii")
    pack = {"format": "eco_r7e_footstep_head", "version": 1, "id": f"r7e_footstep@{digest[:8]}",
            "parent_id": meta["id"], "parent_contract": CONTRACT, "parent_weights_sha256": PARENT_HASH,
            "inputs": INPUTS, "input_min": 0, "input_max": 1, "input_type": "float32",
            "actions": ACTIONS, "target_cm": [0, 0, 200, 410], "dimensions": [68, 32, 4], "activation": "tanh",
            "decision": "first_direct_then_first_run", "cue_ttl_seconds": .6,
            "weights_f32le_b64": encoded, "weights_sha256": digest, "train_seed": saved["seed"],
            "decisions": saved["decisions"], "checkpoint_sha256": sha(checkpoint_path.read_bytes()),
            "config_sha256": sha(json.dumps(saved["config"], sort_keys=True).encode())}
    path = output / "r7e_footstep_head.json"
    write_json(path, pack)
    reloaded, _ = make_heads(0)
    restore_layers(reloaded, base64.b64decode(json.loads(path.read_text())["weights_f32le_b64"], validate=True))
    assert layers_of(reloaded) == raw
    vectors = []
    for index, row in enumerate(meta["golden"]["cases"]):
        hearing = ([.29, 0., .2, .72], [.29, 0., .2, .1047], [0., .29, .2, .1047],
                   [.21, .34, .51, .4247])[index % 4]
        vectors.append(dict(parent=row["obs"], hearing=hearing, parent_mask=row["mask"]))
    # Exact ties and near ties are tested using explicit logic probes in the native test.
    max_error = 0.
    for row in vectors:
        obs = torch.tensor(row["parent"])
        hearing = torch.tensor(row["hearing"])
        with torch.no_grad():
            h = parent[:-1](obs)
            x = torch.cat((h, hearing))
            logits = actor(x)
            assert torch.equal(logits, reloaded(x))
            row.update(hidden=h.tolist(), parent_logits=parent(obs).tolist(), logits=logits.tolist(),
                       action=int(logits.argmax()))
        hidden_native, logits_native = (c.c_float * 64)(), (c.c_float * 4)()
        chosen = native.lib.GoldenHead((c.c_float * (len(raw) // 4)).from_buffer_copy(raw), native.weights,
                                      (c.c_float * 24)(*row["parent"]), (c.c_float * 4)(*row["hearing"]),
                                      hidden_native, logits_native)
        error = float(np.max(np.abs(np.array(row["logits"]) - list(logits_native))))
        max_error = max(error, max_error)
        assert error <= 1e-4 and chosen == row["action"]
        assert np.max(np.abs(np.array(row["hidden"]) - list(hidden_native))) <= 1e-4
    write_json(output / "golden.json", {"max_logit_error": max_error, "vectors": vectors})
    return path, max_error


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, default=HERE / "experiment.json")
    parser.add_argument("--out", type=Path, default=ROOT / "Saved/R7eFootsteps")
    parser.add_argument("--native", type=Path, default=ROOT / "Saved/R7eFootsteps/Encounter.dll")
    parser.add_argument("--budget", type=int)
    parser.add_argument("--smoke", action="store_true")
    parser.add_argument("--resume", action="store_true")
    args = parser.parse_args()
    torch.set_num_threads(1)
    random.seed(0)
    args.out.mkdir(parents=True, exist_ok=True)
    config = json.loads(args.config.read_text())
    parent, weights, meta, provenance = load_parent()
    provenance.update(python=platform.python_version(), torch=str(torch.__version__), numpy=np.__version__,
                      native_adapter_sha256=sha(args.native.read_bytes()), source_sha256=sha((HERE / "Encounter.cpp").read_bytes()))
    write_json(args.out / "provenance.json", provenance)
    native = Native(args.native, weights, config)
    verify_world(native, parent, config, args.out)
    budget = args.budget or (1024 if args.smoke else config["decisions_per_seed"])
    seeds = config["seeds"][:1] if args.smoke else config["seeds"]
    candidates = [train_seed(native, parent, config, args.out, seed, budget, args.resume) for seed in seeds]
    if args.smoke:
        return
    entries = [(file, torch.load(file, map_location="cpu")) for file in candidates]
    candidate, saved = max(entries, key=lambda item: item[1]["selection_score"])
    actor, _ = make_heads(saved["seed"])
    actor.load_state_dict(saved["actor"])
    initial, _ = make_heads(saved["seed"])
    path, logit_error = export(native, parent, meta, actor, saved, candidate, args.out)
    policies = {"r7e": 0, "rule": 4, "long": 3, "initial": policy_of(initial), "trained": policy_of(actor),
                "swapped": policy_of(actor, "swapped"), "removed": policy_of(actor, "removed")}
    evaluation = evaluate(native, parent, policies, config["evaluation_seed"], config["evaluation_pairs"], True)
    evaluation["gate"] = {name: effect["mean"] >= threshold and effect["ci95"][0] > 0. for name, threshold in
                          config["gate"].items() if (effect := evaluation["effects"][name])}
    evaluation["passed"] = all(evaluation["gate"].values())
    evaluation.update(parent=provenance, native_golden_error=logit_error, export_sha256=sha(path.read_bytes()),
                      selected_seed=saved["seed"], selected_decisions=saved["decisions"],
                      seeds=[{"seed": s["seed"], "decisions": s["decisions"], "score": s["selection_score"],
                              "selection_sha256": sha(file.read_bytes()), "actor_sha256": s["actor_sha256"],
                              "initial_sha256": s["initial_sha256"], "action_counts_walk_run": s["counts"].tolist()}
                             for file, s in entries])
    write_json(args.out / "evaluation.json", evaluation)
    print("Evaluation gate:", evaluation["gate"], "passed:", evaluation["passed"], flush=True)
    print("Effects:", evaluation["effects"], flush=True)


if __name__ == "__main__":
    main()
