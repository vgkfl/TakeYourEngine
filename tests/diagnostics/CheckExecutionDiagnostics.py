"""Consume actual Host JSON without reconstructing edges from the input plan."""
import argparse
import copy
import json
import pathlib
import subprocess


def decimal(value):
    assert isinstance(value, str) and value.isdecimal(), value
    number = int(value)
    assert 0 <= number < (1 << 64)
    return number


def validate(document):
    assert document["schemaVersion"] == 1
    data = document["executionDiagnostics"]
    if data["formatVersion"] != 1:
        raise ValueError("unsupported execution diagnostic format")
    graphs = {}
    entries = list(data["trace"].get("graphs", []))
    for plan in data["plans"]:
        decimal(plan["publicationGeneration"])
        expected_count = decimal(plan["expectedPartitionCount"])
        expected = {decimal(item["partition"]) for item in plan["expectedPartitions"]}
        captured = {decimal(part["partition"]) for part in plan["partitions"] if part["partition"] is not None}
        if plan["coverage"] == "complete":
            assert len(plan["partitions"]) == expected_count
            if expected:
                assert expected == captured and len(expected) == expected_count
        else:
            assert not data["planMetadataComplete"]
        for part in plan["partitions"]:
            for key in ("executionSet", "planGeneration", "partition", "fingerprint"):
                if part[key] is not None:
                    decimal(part[key])
            entries.extend(part["graphs"])
    for graph in entries:
        if graph["availability"] != "available":
            assert graph["reason"]
            continue
        identity = decimal(graph["graph"])
        nodes = {decimal(node["id"]): node for node in graph["nodes"]}
        assert len(nodes) == len(graph["nodes"])
        for key in ("logicalEdges", "backendEdges"):
            for edge in graph[key]:
                assert decimal(edge["from"]) in nodes and decimal(edge["to"]) in nodes
                assert edge["reasons"] and edge["kind"] in ("dependency", "ordering")
        for mapping in graph["commandMapping"]:
            assert nodes[decimal(mapping["commandNode"])]["layer"] == "logical_callback"
            assert nodes[decimal(mapping["backendInput"])]["kind"] == "ready"
            assert decimal(mapping["backendOutput"]) in nodes
            if mapping["dispatch"] in ("scheduler_direct", "named_location_strict"):
                assert mapping["dispatchNode"] is None
            else:
                assert decimal(mapping["dispatchNode"]) in nodes
        for node in nodes.values():
            if node["command"]:
                for value in node["command"].values():
                    decimal(value)
            if node["owner"]:
                for value in node["owner"].values():
                    decimal(value)
            if graph["mode"] == "strict_stable" and node["kind"] in ("ready", "scheduler_bridge", "check_point", "start", "terminal"):
                assert not node["scheduledInMode"]
        graphs[identity] = nodes
    trace = data["trace"]
    if trace["availability"] != "available":
        assert trace["reason"] and not trace["complete"] and not data["complete"]
        return data, graphs
    assert trace["complete"] == (trace["windowComplete"] and trace["occurrencesComplete"])
    assert data["complete"] == (data["planMetadataComplete"] and trace["complete"])
    if trace["windowComplete"]:
        assert trace["state"] == "closed" and trace["metadataComplete"]
        assert decimal(trace["dropped"]) == 0 and trace["dropCountExact"]
    for occurrence in trace["occurrences"]:
        assert occurrence["startCoverage"] == ("observed" if occurrence["armObserved"] else "unknown")
        assert occurrence["complete"] == all(occurrence[key] for key in ("armObserved", "terminalObserved", "resetObserved"))
    pairs = {}
    for event in trace["events"]:
        graph = decimal(event["graph"])
        if trace["metadataComplete"]:
            assert graph in graphs
        if graph in graphs and event["node"] is not None:
            assert decimal(event["node"]) in graphs[graph]
        for field in ("sequence", "nanoseconds", "worker"):
            decimal(event[field])
        if event["kind"] in ("callback_begin", "callback_end"):
            key = (graph, event["node"], event["executionSet"], event["epoch"])
            pair = pairs.setdefault(key, {})
            assert event["kind"] not in pair
            pair[event["kind"]] = decimal(event["nanoseconds"])
    for pair in pairs.values():
        if trace["windowComplete"]:
            assert "callback_begin" in pair and "callback_end" in pair
        if "callback_begin" in pair and "callback_end" in pair:
            assert pair["callback_begin"] <= pair["callback_end"]
    return data, graphs


def validate_named(document, mode):
    validate(document)
    expected_dispatch = "named_location_queue" if mode == "parallel" else "named_location_strict"
    matched = []
    for plan in document["executionDiagnostics"]["plans"]:
        if plan["state"] != "active":
            continue
        for part in plan["partitions"]:
            for key in ("executionSet", "planGeneration", "partition"):
                assert decimal(part[key]) > 0
            assert part["planGeneration"] == plan["publicationGeneration"]
            for graph in part["graphs"]:
                if graph["availability"] != "available" or graph["mode"] != mode:
                    continue
                nodes = {node["id"]: node for node in graph["nodes"]}
                for mapping in graph["commandMapping"]:
                    if mapping["dispatch"] != expected_dispatch:
                        continue
                    command = nodes[mapping["commandNode"]]
                    assert command["kind"] == "command" and command["layer"] == "logical_callback"
                    assert command["placementKind"] == "named"
                    assert decimal(command["placementRole"]) == 9
                    assert decimal(command["locationProvider"]) > 0
                    decimal(command["locationIndex"])
                    assert decimal(command["locationGeneration"]) > 0
                    assert command["command"] and command["owner"]
                    assert decimal(command["command"]["host"]) > 0
                    decimal(command["command"]["slot"])
                    assert decimal(command["command"]["generation"]) > 0
                    decimal(command["command"]["expansion"])
                    decimal(command["owner"]["moduleIndex"])
                    for key in ("moduleGeneration", "codeGeneration"):
                        assert decimal(command["owner"][key]) > 0
                    assert nodes[mapping["backendInput"]]["kind"] == "ready"
                    if mode == "strict_stable":
                        assert mapping["dispatchNode"] is None
                    else:
                        assert mapping["dispatchNode"] in nodes
                    matched.append((part, graph, mapping))
    assert matched, "published Named command mapping is missing"
    assert all(graph["mode"] == mode for _, graph, _ in matched)
    rejected = copy.deepcopy(document)
    for plan in rejected["executionDiagnostics"]["plans"]:
        for part in plan["partitions"]:
            for graph in part["graphs"]:
                for mapping in graph.get("commandMapping", []):
                    if mapping["dispatch"] == expected_dispatch:
                        if mode == "strict_stable":
                            mapping["dispatch"] = "ready_callback"
                        else:
                            mapping["dispatchNode"] = None
                        try:
                            validate(rejected)
                        except AssertionError:
                            return
                        raise AssertionError("invalid Named dispatch mapping was accepted")
    raise AssertionError("could not challenge published Named mapping")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--input", required=True)
    parser.add_argument("--fixture")
    parser.add_argument("--real", action="store_true")
    parser.add_argument("--core-host", action="store_true")
    parser.add_argument("--async-trace", action="store_true")
    parser.add_argument("--named-mode", choices=("parallel", "strict_stable"))
    args = parser.parse_args()
    path = pathlib.Path(args.input)
    if args.core_host:
        document = json.loads(path.read_text())
        data, graphs = validate(document)
        assert document["captureMode"] == "detailed" and document["complete"]
        trace = data["trace"]
        assert trace["availability"] == "available" and trace["state"] == "closed"
        assert trace["complete"] and trace["metadataComplete"] and trace["events"] and graphs
        print("real default CoreOnly Host export JSON contract passed")
        return
    if args.named_mode:
        validate_named(json.loads(path.read_text()), args.named_mode)
        print("published Named execution diagnostic JSON contract passed")
        return
    if args.async_trace:
        for mode in ("parallel", "strict"):
            document = json.loads(pathlib.Path(str(path) + "-" + mode + ".json").read_text())
            data, _ = validate(document)
            trace = data["trace"]
            assert trace["complete"] and len(trace["occurrences"]) == 2
            triggers = [trigger for graph in trace["graphs"] for trigger in graph["triggers"]]
            assert len(triggers) == 1 and len(triggers[0]["targets"]) == 2
            later_epoch = False
            for event in trace["events"]:
                occurrence = event["occurrence"]
                if occurrence is None:
                    continue
                assert occurrence["binding"] == triggers[0]["binding"]
                assert occurrence["owner"] == triggers[0]["owner"] and occurrence["scope"] == triggers[0]["scope"]
                if decimal(occurrence["sequence"]) > 0:
                    assert occurrence["work"] and occurrence["originEpoch"]
                    decimal(occurrence["originEpoch"])
                if event["kind"] == "trigger_observation":
                    assert occurrence["samplePhase"] == "query_observation"
                    decimal(occurrence["pendingTargets"])
                    if occurrence["originEpoch"] is not None:
                        later_epoch |= decimal(event["epoch"]) > decimal(occurrence["originEpoch"])
                else:
                    assert event["epoch"] is None and event["node"] is None
                    assert occurrence["pendingTargets"] is None
                    if event["kind"] == "trigger_reset":
                        assert occurrence["samplePhase"] == "before_reset"
            assert later_epoch
        print("real cross-Epoch Trigger JSON contract passed")
        return
    if args.fixture:
        path.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([args.fixture, str(path)], check=True, timeout=10)
    document = json.loads(path.read_text())
    data, graphs = validate(document)
    assert data["trace"]["complete"] and data["trace"]["events"]
    if not args.real:
        large = str((1 << 53) + 17)
        commands = [node for nodes in graphs.values() for node in nodes.values() if node["kind"] == "command"]
        assert commands and all(node["command"]["host"] == large and node["owner"]["codeGeneration"] == large for node in commands)
    if args.real:
        partial_retirements = [plan for plan in data["plans"] if plan["state"] == "retired"
            and len(plan["partitions"]) >= 2 and any(part["retiredInPublication"] is True for part in plan["partitions"])
            and any(part["retiredInPublication"] is False for part in plan["partitions"])]
        assert partial_retirements, "real publication did not exercise retained shared partitions"
        for plan in partial_retirements:
            assert plan["coverage"] == "complete"
            original = next(item for item in document["scheduler"]["plans"]
                if item["state"] == "retired" and item["planGeneration"] == int(plan["publicationGeneration"]))
            assert original["partitions"] == len(plan["partitions"])
    if args.fixture:
        for mode in ("disabled", "overflow"):
            alternative = path.with_stem(path.stem + "-" + mode)
            subprocess.run([args.fixture, str(alternative), mode], check=True, timeout=10)
            observed, _ = validate(json.loads(alternative.read_text()))
            assert not observed["complete"] and not observed["trace"]["complete"]
            if mode == "disabled":
                assert observed["trace"]["availability"] == "disabled"
            else:
                assert decimal(observed["trace"]["dropped"]) > 0
    # Version rejection is a consumer contract, not permissive guessing.
    data["formatVersion"] = 2
    try:
        validate(document)
    except ValueError:
        pass
    else:
        raise AssertionError("unknown format accepted")
    print("execution diagnostic JSON contract passed")


if __name__ == "__main__":
    main()
