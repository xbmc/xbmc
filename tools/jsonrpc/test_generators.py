#!/usr/bin/env python3
#
#  Copyright (C) 2026 Team Kodi
#  This file is part of Kodi - https://kodi.tv
#
#  SPDX-License-Identifier: GPL-2.0-or-later
#  See LICENSES/README.md for more information.
#
"""Tests for the machine-readable API description generators.

The error taxonomy parser is exercised against the real JSONRPCUtils.h.
"""

import json
import os
import re
import shutil
import tempfile
import textwrap
import unittest
from pathlib import Path

import generate_asyncapi
import generate_openrpc
import kodi_schema

try:
    import jsonschema
    from referencing import Registry
    from referencing.jsonschema import DRAFT7
except ImportError:
    jsonschema = None

# Names the directory holding the OpenRPC meta-schema and the JSON Schema
# meta-schema it refers to, as the jsonrpc-docs workflow downloads them
META_SCHEMAS_ENV = "KODI_JSONRPC_META_SCHEMAS"
OPENRPC_META_SCHEMA = "open-rpc-meta-schema-1.14.9.json"
JSON_SCHEMA_META_SCHEMA = "json-schema-tools-meta-schema-1.8.3.json"


class TestErrorTaxonomyParser(unittest.TestCase):

    def setUp(self):
        self.taxonomy = kodi_schema.load_error_taxonomy()

    def test_expected_codes(self):
        by_name = {entry["name"]: entry for entry in self.taxonomy}
        self.assertEqual(by_name["InvalidParams"]["code"], -32602)
        self.assertTrue(by_name["InvalidParams"]["has_data"])
        self.assertEqual(by_name["FailedToExecute"]["code"], -32100)
        self.assertEqual(by_name["AccessDenied"]["code"], -32096)


class TestReasonTaxonomyParser(unittest.TestCase):

    def setUp(self):
        self.reasons = kodi_schema.load_reason_taxonomy()

    def test_expected_reason(self):
        by_name = {entry["name"]: entry for entry in self.reasons}
        self.assertEqual(by_name["nothing-playing"]["enumerator"], "NothingPlaying")


class TestLiteralParsing(unittest.TestCase):

    HEADER = textwrap.dedent("""
        enum JSONRPC_STATUS
        {
          OK = 0,
          MethodNotFound = -32601,
          InvalidParams = -32602,
        };

        inline constexpr std::array<JsonRpcStatusDescription, 2> JSONRPC_STATUS_DESCRIPTIONS{{
            {MethodNotFound, "MethodNotFound", "Method not found.",
             "One literal "
             "and the next.",
             false},
            {InvalidParams, "InvalidParams", "Invalid params.", "Names the \\"data\\" member.", true},
        }};

        enum class Reason
        {
          NothingPlaying,
        };

        inline constexpr JsonRpcReasonDescription JSONRPC_REASON_DESCRIPTIONS[] = {
            {Reason::NothingPlaying, "nothing-playing",
             "One literal "
             "and the next."},
        };
        """)

    def setUp(self):
        self.tempdir = tempfile.TemporaryDirectory()
        self.header = Path(self.tempdir.name) / "JSONRPCUtils.h"
        self.header.write_text(self.HEADER, encoding="utf-8")

    def tearDown(self):
        self.tempdir.cleanup()

    def test_split_literals_are_joined(self):
        errors = {entry["name"]: entry for entry in kodi_schema.load_error_taxonomy(self.header)}
        self.assertEqual(errors["MethodNotFound"]["description"], "One literal and the next.")
        reasons = kodi_schema.load_reason_taxonomy(self.header)
        self.assertEqual(reasons[0]["description"], "One literal and the next.")

    def test_escaped_quotes_are_unescaped(self):
        errors = {entry["name"]: entry for entry in kodi_schema.load_error_taxonomy(self.header)}
        self.assertEqual(errors["InvalidParams"]["description"], 'Names the "data" member.')


class TestOpenRpcDocument(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        cls.document = generate_openrpc.build_document()

    @unittest.skipIf(jsonschema is None, "jsonschema is not installed")
    def test_validates_against_the_openrpc_meta_schema(self):
        directory = os.environ.get(META_SCHEMAS_ENV)
        if not directory:
            self.skipTest(f"{META_SCHEMAS_ENV} is not set")
        missing = [name for name in (OPENRPC_META_SCHEMA, JSON_SCHEMA_META_SCHEMA)
                   if not (Path(directory) / name).is_file()]
        if missing:
            self.skipTest(f"{', '.join(missing)} not in {directory}")

        def load(name):
            return json.loads((Path(directory) / name).read_text(encoding="utf-8"))

        # The registry holds every schema the meta-schema refers to, so
        # nothing is fetched; it uses both spellings of the one URL.
        json_schema = DRAFT7.create_resource(load(JSON_SCHEMA_META_SCHEMA))
        registry = Registry().with_resources(
            (uri, json_schema) for uri in ("https://meta.json-schema.tools",
                                           "https://meta.json-schema.tools/"))
        validator = jsonschema.Draft7Validator(load(OPENRPC_META_SCHEMA),
                                               registry=registry)
        validator.validate(self.document)

    def test_method_count(self):
        expected = len(kodi_schema.load_service()["methods"])
        self.assertEqual(len(self.document["methods"]), expected)

    def test_all_refs_resolve(self):
        schemas = self.document["components"]["schemas"]
        errors = self.document["components"]["errors"]
        refs = kodi_schema.collect_refs(self.document, prefix="")
        self.assertTrue(refs)
        for ref in refs:
            if ref.startswith("#/components/schemas/"):
                name = ref[len("#/components/schemas/"):]
                self.assertIn(name, schemas)
            elif ref.startswith("#/components/errors/"):
                name = ref[len("#/components/errors/"):]
                self.assertIn(name, errors)
            elif ref.startswith(generate_openrpc.REASON_PREFIX):
                name = ref[len(generate_openrpc.REASON_PREFIX):]
                self.assertIn(name, self.document["components"]["x-kodi-reasons"])
            else:
                self.fail(f"unexpected ref form: {ref}")

    def test_a_method_carries_its_declared_reasons(self):
        seek = next(method for method in self.document["methods"]
                    if method["name"] == "Player.Seek")
        self.assertIn({"$ref": generate_openrpc.REASON_PREFIX + "not-seekable"},
                      seek["x-kodi-reasons"]["FailedToExecute"])
        self.assertIn({"$ref": "#/components/errors/FailedToExecute"}, seek["errors"])

    def test_every_reason_is_a_component(self):
        names = {entry["name"] for entry in kodi_schema.load_reason_taxonomy()}
        self.assertEqual(names, set(self.document["components"]["x-kodi-reasons"]))

    def test_runtime_enums_are_placeholders(self):
        schemas = self.document["components"]["schemas"]
        self.assertTrue(schemas["Input.Action"].get("x-kodi-runtime-enum"))
        self.assertTrue(schemas["GUI.Window"].get("x-kodi-runtime-enum"))

    @unittest.skipIf(jsonschema is None, "jsonschema is not installed")
    def test_a_composed_type_admits_its_bases_properties_and_nothing_else(self):
        def errors(name, instance):
            validator = jsonschema.Draft202012Validator({
                "components": self.document["components"],
                "$ref": kodi_schema.COMPONENT_SCHEMA_PREFIX + name,
            })
            return [error.message for error in validator.iter_errors(instance)]

        control = {"type": "toggle", "format": "boolean", "delayed": False}
        setting = {"id": "a.b", "label": "A", "help": "", "type": "boolean",
                   "enabled": True, "level": "basic", "control": control,
                   "value": True, "default": False}
        path = {"id": "a.c", "label": "C", "type": "path", "enabled": True,
                "level": "basic", "value": "", "default": "", "allowEmpty": True,
                "allowNewOption": False, "writable": True}
        category = {"id": "c", "label": "C",
                    "groups": [{"id": "g", "settings": [setting, path]}]}

        self.assertEqual(errors("Setting.Details.SettingBool", setting), [])
        self.assertEqual(errors("Setting.Details.SettingPath", path), [])
        self.assertEqual(errors("Setting.Details.Category", category), [])
        self.assertEqual(errors("Setting.Details.Setting", setting), [])
        self.assertTrue(errors("Setting.Details.SettingBool", dict(setting, unknown=1)))


class TestUnresolvedReferences(unittest.TestCase):

    def test_runtime_enums_are_the_ones_the_code_registers(self):
        source = (kodi_schema.REPO_ROOT / "xbmc" / "interfaces" / "json-rpc"
                  / "JSONRPC.cpp").read_text(encoding="utf-8")
        registered = set(re.findall(r'AddEnum\("([^"]+)"', source))
        self.assertEqual(registered, set(kodi_schema.RUNTIME_ENUM_TYPES))

    def test_a_reference_to_nothing_is_an_error(self):
        with tempfile.TemporaryDirectory() as tempdir:
            schema_dir = Path(tempdir)
            for name in ("methods.json", "types.json", "notifications.json"):
                shutil.copy(kodi_schema.SCHEMA_DIR / name, schema_dir / name)
            methods = json.loads((schema_dir / "methods.json").read_text(encoding="utf-8"))
            methods["JSONRPC.Version"]["returns"] = {"$ref": "#/$defs/Nonexistent.Type"}
            (schema_dir / "methods.json").write_text(json.dumps(methods), encoding="utf-8")
            with self.assertRaises(ValueError) as raised:
                kodi_schema.load_service(schema_dir)
            self.assertIn("Nonexistent.Type", str(raised.exception))


class TestAsyncApiDocument(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        cls.document = generate_asyncapi.build_document()

    def test_counts(self):
        expected = len(kodi_schema.load_service()["notifications"])
        self.assertEqual(len(self.document["operations"]), expected)
        self.assertEqual(len(self.document["components"]["messages"]), expected)
        self.assertEqual(
            len(self.document["channels"]["jsonrpc"]["messages"]), expected)

    def test_all_refs_resolve(self):
        schemas = self.document["components"]["schemas"]
        messages = self.document["components"]["messages"]
        channel_messages = self.document["channels"]["jsonrpc"]["messages"]
        refs = kodi_schema.collect_refs(self.document, prefix="")
        self.assertTrue(refs)
        for ref in refs:
            if ref.startswith("#/components/schemas/"):
                name = ref[len("#/components/schemas/"):]
                self.assertIn(name, schemas)
            elif ref.startswith("#/components/messages/"):
                name = ref[len("#/components/messages/"):]
                self.assertIn(name, messages)
            elif ref.startswith("#/channels/jsonrpc/messages/"):
                name = ref[len("#/channels/jsonrpc/messages/"):]
                self.assertIn(name, channel_messages)
            elif ref == "#/channels/jsonrpc":
                self.assertIn("jsonrpc", self.document["channels"])
            else:
                self.fail(f"unexpected ref form: {ref}")

    def test_schema_closure_is_closed(self):
        schemas = self.document["components"]["schemas"]
        refs = kodi_schema.collect_refs(schemas, prefix="")
        for ref in refs:
            self.assertTrue(ref.startswith("#/components/schemas/"))
            self.assertIn(ref[len("#/components/schemas/"):], schemas)


if __name__ == "__main__":
    unittest.main()
