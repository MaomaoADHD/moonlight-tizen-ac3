#!/usr/bin/env python3
"""Normalize the outer Tizen manifest for the Moonlight hybrid WGT."""
import re
import sys
import zipfile
import xml.etree.ElementTree as ET

NAMESPACE = "http://tizen.org/ns/packages"
WMP_APPID = "MoonLightS.WmpService"
SUPERVISOR_APPID = "MoonLightS.WmpSupervisor"
DIAGNOSTICS_APPID = "MoonLightS.TvAudioDiagnostics"
# Tizen Core derives this temporary identity from the .NET assembly name.
# It is replaced below with the canonical app declaration from the signed WMP TPK.
WMP_GENERATED_APPID = "MoonLightS.MoonlightHost"
DIAGNOSTICS_GENERATED_APPID = "MoonLightS.MoonlightTvAudioDiagnostics"
AMBILIGHT_APPID = "MoonLightS.MoonlightAmbilight"


def fail(message):
    raise SystemExit(message)


def local_name(node):
    return node.tag.rsplit("}", 1)[-1]


def normalized_appid(value):
    return re.sub(r"[^a-z0-9]", "", (value or "").casefold())


def set_root_text(root, name, value):
    matches = [child for child in list(root) if local_name(child) == name]
    node = matches[0] if matches else None
    for duplicate in matches[1:]:
        root.remove(duplicate)
    if node is None:
        node = ET.Element(f"{{{NAMESPACE}}}{name}")
        # Keep package identity metadata together before service declarations.
        insert_at = 0
        for child in list(root):
            if local_name(child) in {"label", "author", "description"}:
                insert_at += 1
        root.insert(insert_at, node)
    node.text = value


def main():
    if len(sys.argv) != 5:
        fail("Usage: normalize-hybrid-manifest.py HYBRID_MANIFEST AMBILIGHT_TPK WMP_TPK TV_AUDIO_DIAGNOSTICS_TPK")

    hybrid_manifest, ambilight_tpk, wmp_tpk, diagnostics_tpk = sys.argv[1:]
    ET.register_namespace("", NAMESPACE)
    tree = ET.parse(hybrid_manifest)
    root = tree.getroot()

    if root.get("package") != "MoonLightS":
        fail("Hybrid package identity must remain MoonLightS")
    root.set("api-version", "5.0")

    service_apps = [node for node in root.iter() if local_name(node) == "service-application"]
    ambilight_apps = [node for node in service_apps if node.get("appid") == AMBILIGHT_APPID]
    if len(ambilight_apps) != 1:
        found = [node.get("appid") for node in service_apps]
        fail(f"Hybrid manifest must contain exactly one Ambilight service; found {found!r}")

    ambilight = ambilight_apps[0]
    expected_ambilight = {
        "api-version": "5",
        "exec": "MoonlightAmbilight.dll",
        "type": "dotnet",
    }
    for key, value in expected_ambilight.items():
        if ambilight.get(key) != value:
            fail(f"Ambilight service {key} must be {value!r}")
    if not any(
        local_name(node) == "background-category"
        and node.get("value") == "background-network"
        for node in ambilight
    ):
        fail("Ambilight service must declare the background-network category")

    # Validate the actual Ambilight TPK as well as the outer manifest.
    with zipfile.ZipFile(ambilight_tpk) as package:
        ambilight_root = ET.fromstring(package.read("tizen-manifest.xml"))
        if "bin/MoonlightAmbilight.dll" not in package.namelist():
            fail("Ambilight TPK is missing bin/MoonlightAmbilight.dll")
        if not package.read("bin/MoonlightAmbilight.dll"):
            fail("Ambilight TPK contains an empty MoonlightAmbilight.dll")
    if ambilight_root.get("package") != "MoonLightS" or ambilight_root.get("api-version") != "5.0":
        fail("Ambilight TPK package identity/API target changed")
    ambilight_privileges = {
        (node.text or "").strip()
        for node in ambilight_root.iter()
        if local_name(node) == "privilege"
    }
    required_ambilight_privileges = {
        "http://tizen.org/privilege/internet",
        "http://tizen.org/privilege/network.get",
    }
    if not required_ambilight_privileges <= ambilight_privileges:
        fail("Ambilight TPK is missing required network privileges")
    ambilight_tpk_apps = [
        node for node in ambilight_root.iter()
        if local_name(node) == "service-application"
    ]
    if len(ambilight_tpk_apps) != 1 or ambilight_tpk_apps[0].get("appid") != AMBILIGHT_APPID:
        fail("Ambilight TPK must contain exactly one canonical MoonLightS.MoonlightAmbilight application")
    for key, value in expected_ambilight.items():
        if ambilight_tpk_apps[0].get(key) != value:
            fail(f"Ambilight TPK service {key} must be {value!r}")
    if not any(
        local_name(node) == "background-category"
        and node.get("value") == "background-network"
        for node in ambilight_tpk_apps[0]
    ):
        fail("Ambilight TPK service must declare the background-network category")

    wmp_keys = {
        normalized_appid(WMP_APPID),
        normalized_appid(WMP_GENERATED_APPID),
        normalized_appid(SUPERVISOR_APPID),
    }
    diagnostics_key = normalized_appid(DIAGNOSTICS_APPID)
    diagnostics_generated_key = normalized_appid(DIAGNOSTICS_GENERATED_APPID)
    unexpected = [
        node.get("appid") for node in service_apps
        if node is not ambilight
        and normalized_appid(node.get("appid")) not in wmp_keys
        and normalized_appid(node.get("appid")) != diagnostics_key
        and normalized_appid(node.get("appid")) != diagnostics_generated_key
    ]
    if unexpected:
        fail(f"Hybrid manifest contains unexpected service applications: {unexpected!r}")

    with zipfile.ZipFile(wmp_tpk) as package:
        wmp_root = ET.fromstring(package.read("tizen-manifest.xml"))
    wmp_apps = [node for node in wmp_root.iter() if local_name(node) == "service-application"]
    wmp_by_id = {node.get("appid"): node for node in wmp_apps}
    if len(wmp_apps) != 2 or set(wmp_by_id) != {WMP_APPID, SUPERVISOR_APPID}:
        fail("WMP TPK must contain exactly WMP and its independent supervisor")

    canonical_wmp = wmp_by_id[WMP_APPID]
    canonical_supervisor = wmp_by_id[SUPERVISOR_APPID]
    if wmp_root.get("package") != "MoonLightS" or wmp_root.get("api-version") != "5.0":
        fail("WMP .NET TPK must target Tizen 5.0 / API 5")
    with zipfile.ZipFile(wmp_tpk) as package:
        if "bin/MoonlightHost.dll" not in package.namelist():
            fail("WMP .NET TPK is missing bin/MoonlightHost.dll")
        for engine_name in ("res/lib/libmlengine_legacy.so", "res/lib/libmlengine_tizen10.so", "res/lib/libmoonlight_tv_audio_diagnostics.so"): 
            if engine_name not in package.namelist():
                fail("WMP .NET TPK is missing " + engine_name)
    expected_wmp = {
        "exec": "MoonlightHost.dll",
        "api-version": "5",
        "nodisplay": "true",
        "multiple": "false",
        "type": "dotnet",
        "taskmanage": "false",
    }
    for key, value in expected_wmp.items():
        if canonical_wmp.get(key) != value:
            fail(f"WMP TPK service {key} must be {value!r}")
    expected_supervisor = {
        "exec": "MoonlightHost.dll", "api-version": "5", "nodisplay": "true",
        "multiple": "false", "type": "dotnet", "taskmanage": "false",
    }
    for key, value in expected_supervisor.items():
        if canonical_supervisor.get(key) != value:
            fail(f"WMP supervisor manifest {key} must be {value!r}")
    if not any(
        local_name(node) == "background-category"
        and node.get("value") == "background-network"
        for node in canonical_wmp
    ):
        fail("WMP TPK service must declare the background-network category")
    if not any(
        local_name(node) == "background-category"
        and node.get("value") == "background-network"
        for node in canonical_supervisor
    ):
        fail("WMP supervisor TPK service must declare the background-network category")
    with zipfile.ZipFile(diagnostics_tpk) as package:
        diagnostics_root = ET.fromstring(package.read("tizen-manifest.xml"))
        diagnostics_names = set(package.namelist())
        for required_file in ("bin/MoonlightTvAudioDiagnostics.dll", "res/lib/libmoonlight_tv_audio_diagnostics.so"):
            if required_file not in diagnostics_names or not package.read(required_file):
                fail("TV diagnostics TPK is missing " + required_file)
    if diagnostics_root.get("package") != "MoonLightS" or diagnostics_root.get("api-version") != "5.0":
        fail("TV diagnostics TPK must target Tizen 5.0 / API 5")
    diagnostics_apps = [
        node for node in diagnostics_root.iter()
        if local_name(node) == "service-application"
    ]
    if len(diagnostics_apps) != 1 or diagnostics_apps[0].get("appid") != DIAGNOSTICS_APPID:
        fail("TV diagnostics TPK must contain exactly one canonical diagnostics service")
    canonical_diagnostics = diagnostics_apps[0]
    expected_diagnostics = {
        "exec": "MoonlightTvAudioDiagnostics.dll", "api-version": "5",
        "nodisplay": "true", "multiple": "false", "type": "dotnet",
        "taskmanage": "false",
    }
    for key, value in expected_diagnostics.items():
        if canonical_diagnostics.get(key) != value:
            fail(f"TV diagnostics service manifest {key} must be {value!r}")
    if not any(
        local_name(node) == "background-category"
        and node.get("value") == "background-network"
        for node in canonical_diagnostics
    ):
        fail("TV diagnostics service must declare the background-network category")

    # Tizen Core embeds dependency TPKs but does not reliably merge their
    # package-level privileges into the outer WGT manifest. Merge the exact
    # declarations from both independently built service TPKs before validating
    # the final package manifest.
    privileges_node = next(
        (node for node in list(root) if local_name(node) == "privileges"),
        None,
    )
    if privileges_node is None:
        privileges_node = ET.Element(f"{{{NAMESPACE}}}privileges")
        dependencies_node = next(
            (node for node in list(root) if local_name(node) == "dependencies"),
            None,
        )
        insert_at = list(root).index(dependencies_node) if dependencies_node is not None else len(root)
        root.insert(insert_at, privileges_node)

    declared_privileges = {
        (node.text or "").strip()
        for node in privileges_node
        if local_name(node) == "privilege"
    }
    for service_root in (wmp_root, diagnostics_root):
        for node in service_root.iter():
            if local_name(node) != "privilege":
                continue
            privilege = (node.text or "").strip()
            if privilege and privilege not in declared_privileges:
                ET.SubElement(privileges_node, f"{{{NAMESPACE}}}privilege").text = privilege
                declared_privileges.add(privilege)

    required_privileges = {
        "http://tizen.org/privilege/internet",
        "http://tizen.org/privilege/network.get",
        "http://tizen.org/privilege/appmanager.launch",
        "http://developer.samsung.com/privilege/esplay",
    }
    missing_privileges = sorted(required_privileges - declared_privileges)
    if missing_privileges:
        fail("Hybrid manifest is missing required service privileges: " + ", ".join(missing_privileges))

    # Replace temporary .NET assembly-derived declarations and any expanded
    # WMP/diagnostics declarations with canonical declarations from their
    # independently signed service TPKs exactly once.
    for node in service_apps:
        if normalized_appid(node.get("appid")) in wmp_keys or normalized_appid(node.get("appid")) in {diagnostics_key, diagnostics_generated_key}:
            root.remove(node)

    # Service applications belong before shortcut-list, privileges and the
    # remaining package-level sections. Insert the independent services after Ambilight.
    existing_service_positions = [
        index for index, node in enumerate(list(root))
        if local_name(node) == "service-application"
    ]
    if not existing_service_positions:
        fail("Hybrid manifest lost the Ambilight service while normalizing WMP")
    insert_at = max(existing_service_positions) + 1
    root.insert(insert_at, canonical_wmp)
    root.insert(insert_at + 1, canonical_supervisor)
    root.insert(insert_at + 2, canonical_diagnostics)

    final_apps = [node for node in root.iter() if local_name(node) == "service-application"]
    final_ids = [node.get("appid") for node in final_apps]
    if len(final_apps) != 4 or set(final_ids) != {AMBILIGHT_APPID, WMP_APPID, SUPERVISOR_APPID, DIAGNOSTICS_APPID}:
        fail(f"Final hybrid manifest must declare Ambilight, WMP, supervisor and TV diagnostics; found {final_ids!r}")

    root_children = list(root)
    service_positions = [
        index for index, node in enumerate(root_children)
        if local_name(node) == "service-application"
    ]
    trailing_positions = [
        index for index, node in enumerate(root_children)
        if local_name(node) in {
            "shortcut-list", "privileges", "dependencies",
            "provides-appdefined-privileges",
        }
    ]
    if trailing_positions and max(service_positions) >= min(trailing_positions):
        fail("Service applications must precede shortcut-list, privileges and package dependencies")

    # Preserve the package-level label used by the previously generated WGTs.
    set_root_text(root, "label", "Moonlight Tizen Services")
    set_root_text(root, "author", "Moonlight Tizen")
    set_root_text(
        root,
        "description",
        "Native Moonlight Tizen services: WMP playback, process supervision, TV audio diagnostics and Ambilight.",
    )

    tree.write(hybrid_manifest, encoding="UTF-8", xml_declaration=True)
    print("Hybrid manifest normalized: package metadata is accurate and exactly four services are declared.")


if __name__ == "__main__":
    main()
