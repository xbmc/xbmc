/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JSONRPCTestUtils.h"

#include <string>

#include <gtest/gtest.h>

using namespace JSONRPC;

namespace
{

void ExpectVariantEq(const CVariant& expected, const CVariant& actual)
{
  EXPECT_TRUE(expected == actual) << "expected: " << ToJson(expected)
                                  << "\n  actual: " << ToJson(actual);
}

} // unnamed namespace

class TestJSONServiceDescription : public JSONServiceDescriptionTestBase
{
};

TEST_F(TestJSONServiceDescription, EveryShippedMethodHasAHandler)
{
  AddShippedServiceDescription();

  for (const auto& [name, definition] : ShippedMethods())
  {
    std::string key = name;
    StringUtils::ToLower(key);
    MethodCall call;
    CVariant output;
    EXPECT_NE(MethodNotFound,
              CJSONServiceDescription::CheckCall(key.c_str(), CVariant{}, &m_transport, &m_client,
                                                 false, call, output))
        << name << " is declared but not registered";
    EXPECT_TRUE(call) << name << " has no handler";
  }
}

TEST_F(TestJSONServiceDescription, APropertyLeftOutOfSetPropertiesStaysUnset)
{
  AddShippedServiceDescription();

  CVariant output;
  ASSERT_EQ(OK, Call("Player.SetProperties", R"({"properties": {"muted": true}})", output));

  EXPECT_TRUE(output["properties"]["volume"].isNull())
      << "an omitted volume must not reach the handler as 0";
  EXPECT_TRUE(output["properties"]["muted"].asBoolean());
}

TEST_F(TestJSONServiceDescription, MissingRequiredParameter)
{
  ASSERT_TRUE(AddTestMethod(
      "Test.Required",
      R"([ { "name": "value", "required": true, "schema": { "type": "string" } } ])"));

  CVariant output;
  EXPECT_EQ(InvalidParams, Call("Test.Required", "{}", output));
  ExpectVariantEq(ParseJson(R"({
    "method": "Test.Required",
    "stack": { "name": "value", "type": "string", "message": "Missing parameter" }
  })"),
                  output);
}

TEST_F(TestJSONServiceDescription, ObjectParameter)
{
  ASSERT_TRUE(AddTestMethod("Test.Object", R"([
      { "name": "opts", "required": true, "schema": {
          "type": "object",
          "properties": {
            "path": { "type": "string" },
            "mode": { "type": "string", "default": "fast" }
          },
          "required": ["path"],
          "additionalProperties": false } },
      { "name": "speed", "schema": { "type": "integer", "default": 5 } }
    ])"));

  // A missing required property names the property and its type in the error data
  CVariant output;
  EXPECT_EQ(InvalidParams, Call("Test.Object", R"({"opts": {}})", output));
  ExpectVariantEq(ParseJson(R"({
    "method": "Test.Object",
    "stack": {
      "name": "opts",
      "type": "object",
      "property": { "name": "path", "type": "string" },
      "message": "Missing property"
    }
  })"),
                  output);

  // A property of the wrong type carries the message on the property frame
  EXPECT_EQ(InvalidParams, Call("Test.Object", R"({"opts": {"path": 7}})", output));
  ExpectVariantEq(ParseJson(R"({
    "method": "Test.Object",
    "stack": {
      "name": "opts",
      "type": "object",
      "property": { "name": "path", "type": "string", "message": "Invalid type integer received" }
    }
  })"),
                  output);

  // Optional properties and parameters are filled from their defaults
  EXPECT_EQ(OK, Call("Test.Object", R"({"opts": {"path": "/x"}})", output));
  ExpectVariantEq(ParseJson(R"({ "opts": { "mode": "fast", "path": "/x" }, "speed": 5 })"), output);
}

TEST_F(TestJSONServiceDescription, UnionParameter)
{
  ASSERT_TRUE(AddTestMethod("Test.Union", R"([
      { "name": "target", "required": true, "schema": { "anyOf": [
          { "type": "object",
            "properties": { "movieId": { "type": "integer" } },
            "required": ["movieId"],
            "additionalProperties": false },
          { "type": "object",
            "properties": { "songId": { "type": "integer" } },
            "required": ["songId"],
            "additionalProperties": false }
        ] } },
      { "name": "when", "schema": { "anyOf": [
          { "type": "null" },
          { "type": "string", "enum": ["now", "later"] }
        ], "default": null } },
      { "name": "flag", "schema": { "type": ["null", "boolean"], "default": null } }
    ])"));

  CVariant output;
  EXPECT_EQ(OK, Call("Test.Union", R"({"target": {"movieId": 3}})", output));
  ExpectVariantEq(ParseJson(R"({ "target": { "movieId": 3 }, "when": null, "flag": null })"),
                  output);

  EXPECT_EQ(OK, Call("Test.Union", R"({"target": {"songId": 7}, "when": "later", "flag": true})",
                     output));
  ExpectVariantEq(ParseJson(R"({ "target": { "songId": 7 }, "when": "later", "flag": true })"),
                  output);

  // No union branch accepts the value: the error carries the OR'd type list
  EXPECT_EQ(InvalidParams, Call("Test.Union", R"({"target": {"foo": 1}})", output));
  ExpectVariantEq(ParseJson(R"({
    "method": "Test.Union",
    "stack": {
      "name": "target",
      "type": "object",
      "message": "Received value does not match any of the union type definitions"
    }
  })"),
                  output);

  // A value matching the type mask but no branch constraint fails the union check
  EXPECT_EQ(InvalidParams,
            Call("Test.Union", R"({"target": {"movieId": 3}, "when": "never"})", output));
  ExpectVariantEq(ParseJson(R"({
    "method": "Test.Union",
    "stack": {
      "name": "when",
      "type": ["null", "string"],
      "message": "Received value does not match any of the union type definitions"
    }
  })"),
                  output);

  // A value outside the OR'd type mask fails before any branch is tried
  EXPECT_EQ(InvalidParams, Call("Test.Union", R"({"target": {"movieId": 3}, "when": 5})", output));
  ExpectVariantEq(ParseJson(R"({
    "method": "Test.Union",
    "stack": {
      "name": "when",
      "type": ["null", "string"],
      "message": "Invalid type integer received"
    }
  })"),
                  output);

  // Pure string unions behave identically
  EXPECT_EQ(InvalidParams, Call("Test.Union", R"({"target": {"movieId": 3}, "flag": 1})", output));
  ExpectVariantEq(ParseJson(R"({
    "method": "Test.Union",
    "stack": {
      "name": "flag",
      "type": ["null", "boolean"],
      "message": "Invalid type integer received"
    }
  })"),
                  output);
}

TEST_F(TestJSONServiceDescription, ExtendedType)
{
  ASSERT_TRUE(CJSONServiceDescription::AddType(R"({"Base.A": {
    "type": "object",
    "properties": {
      "a": { "type": "string" },
      "shared": { "type": "integer", "default": 1 }
    },
    "required": ["a"]
  }})"));
  ASSERT_TRUE(CJSONServiceDescription::AddType(R"({"Derived.B": {
    "allOf": [ { "$ref": "#/$defs/Base.A" } ],
    "properties": {
      "b": { "type": "boolean" },
      "shared": { "type": "integer", "default": 2 }
    },
    "required": ["b"]
  }})"));
  ASSERT_TRUE(AddTestMethod(
      "Test.Extends",
      R"([ { "name": "data", "required": true, "schema": { "$ref": "#/$defs/Derived.B" } } ])"));
  CJSONServiceDescription::ResolveReferences();

  // The base type is validated first and fills the output first; the derived
  // type's defaults overwrite the base's for same-named optional properties
  CVariant output;
  EXPECT_EQ(OK, Call("Test.Extends", R"({"data": {"a": "x", "b": true}})", output));
  ExpectVariantEq(ParseJson(R"({ "data": { "a": "x", "b": true, "shared": 2 } })"), output);

  // A value failing the base type reports the extended type by name
  EXPECT_EQ(InvalidParams, Call("Test.Extends", R"({"data": {"b": true}})", output));
  ExpectVariantEq(ParseJson(R"({
    "method": "Test.Extends",
    "stack": {
      "name": "Base.A",
      "type": "object",
      "property": { "name": "a", "type": "string" },
      "message": "value does not match extended type Base.A"
    }
  })"),
                  output);
}

//! \brief A composition closed with unevaluatedProperties admits what it and its bases declare
TEST_F(TestJSONServiceDescription, AClosedCompositionAdmitsWhatItsBasesDeclare)
{
  ASSERT_TRUE(CJSONServiceDescription::AddType(R"({"Closed.Base": {
    "type": "object",
    "properties": { "a": { "type": "string" } }
  }})"));
  ASSERT_TRUE(CJSONServiceDescription::AddType(R"({"Closed.Middle": {
    "allOf": [ { "$ref": "#/$defs/Closed.Base" } ],
    "properties": { "b": { "type": "integer" } }
  }})"));
  ASSERT_TRUE(CJSONServiceDescription::AddType(R"({"Closed.Derived": {
    "allOf": [ { "$ref": "#/$defs/Closed.Middle" } ],
    "properties": { "c": { "type": "boolean" } },
    "unevaluatedProperties": false
  }})"));
  ASSERT_TRUE(AddTestMethod(
      "Test.Closed",
      R"([ { "name": "data", "required": true, "schema": { "$ref": "#/$defs/Closed.Derived" } } ])"));
  CJSONServiceDescription::ResolveReferences();

  CVariant output;
  EXPECT_EQ(OK, Call("Test.Closed", R"({"data": {"a": "x", "b": 1, "c": true}})", output));
  EXPECT_EQ(InvalidParams, Call("Test.Closed", R"({"data": {"a": "x", "d": 1}})", output));
  EXPECT_EQ("Unexpected unevaluated properties received", output["stack"]["message"].asString());

  const CVariant types{Introspect()["$defs"]};
  EXPECT_FALSE(types["Closed.Derived"]["unevaluatedProperties"].asBoolean(true));
  EXPECT_FALSE(types["Closed.Middle"].isMember("unevaluatedProperties"));
  EXPECT_FALSE(types["Closed.Derived"].isMember("additionalProperties"));
}

//! \brief Only the boolean form is understood, so a schema in its place is not read as open
TEST_F(TestJSONServiceDescription, AnUnevaluatedPropertiesSchemaFailsParse)
{
  EXPECT_FALSE(CJSONServiceDescription::AddType(R"({"Closed.Schema": {
    "type": "object",
    "unevaluatedProperties": { "type": "string" }
  }})"));
}

TEST_F(TestJSONServiceDescription, ForwardReferences)
{
  // A reference to a type that arrives later parks until the base has parsed; methods are
  // registered only after all types, as at startup.
  EXPECT_FALSE(CJSONServiceDescription::AddType(R"({"C.Container": {
    "type": "object",
    "properties": { "inner": { "$ref": "#/$defs/C.Base" } },
    "required": ["inner"]
  }})"));
  EXPECT_TRUE(CJSONServiceDescription::AddType(R"({"C.Base": {
    "type": "object",
    "properties": {
      "x": { "type": "integer" },
      "y": { "type": "integer", "default": 9 }
    },
    "required": ["x"]
  }})"));
  CJSONServiceDescription::ResolveReferences();

  EXPECT_NE(nullptr, CJSONServiceDescription::GetType("C.Container"));
  EXPECT_NE(nullptr, CJSONServiceDescription::GetType("C.Base"));
  EXPECT_TRUE(AddTestMethod(
      "Test.Forward",
      R"([ { "name": "data", "required": true, "schema": { "$ref": "#/$defs/C.Container" } } ])"));

  CVariant output;
  EXPECT_EQ(OK, Call("Test.Forward", R"({"data": {"inner": {"x": 1}}})", output));
  ExpectVariantEq(ParseJson(R"({ "data": { "inner": { "x": 1, "y": 9 } } })"), output);
}

//! \brief Two types referencing each other resolve, whichever arrives first
TEST_F(TestJSONServiceDescription, MutuallyReferencingTypes)
{
  EXPECT_FALSE(CJSONServiceDescription::AddType(R"({"Cycle.A": {
    "type": "object",
    "properties": { "b": { "$ref": "#/$defs/Cycle.B" } }
  }})"));
  EXPECT_TRUE(CJSONServiceDescription::AddType(R"({"Cycle.B": {
    "type": "object",
    "properties": { "a": { "$ref": "#/$defs/Cycle.A" }, "n": { "type": "integer", "default": 3 } }
  }})"));
  CJSONServiceDescription::ResolveReferences();

  ASSERT_NE(nullptr, CJSONServiceDescription::GetType("Cycle.A"));
  ASSERT_TRUE(AddTestMethod(
      "Test.Cycle",
      R"([ { "name": "data", "required": true, "schema": { "$ref": "#/$defs/Cycle.A" } } ])"));

  // Both types validate: the default of the second fills in, and its constraint holds
  CVariant output;
  EXPECT_EQ(OK, Call("Test.Cycle", R"({"data": {"b": {"a": {}}}})", output));
  EXPECT_EQ(3, output["data"]["b"]["n"].asInteger());
  EXPECT_EQ(InvalidParams, Call("Test.Cycle", R"({"data": {"b": {"n": "x"}}})", output));
}

/*!
 A derived type registered before its base is replayed only once the base has parsed, so its
 own properties and defaults are enforced.
 */
TEST_F(TestJSONServiceDescription, ForwardCompositionReference)
{
  EXPECT_FALSE(CJSONServiceDescription::AddType(R"({"Late.Derived": {
    "allOf": [ { "$ref": "#/$defs/Late.Base" } ],
    "properties": {
      "b": { "type": "boolean" },
      "shared": { "type": "integer", "default": 2 }
    },
    "required": ["b"]
  }})"));
  EXPECT_TRUE(CJSONServiceDescription::AddType(R"({"Late.Base": {
    "type": "object",
    "properties": {
      "a": { "type": "string" },
      "shared": { "type": "integer", "default": 1 }
    },
    "required": ["a"]
  }})"));
  CJSONServiceDescription::ResolveReferences();

  ASSERT_NE(nullptr, CJSONServiceDescription::GetType("Late.Derived"));
  ASSERT_TRUE(AddTestMethod(
      "Test.LateExtends",
      R"([ { "name": "data", "required": true, "schema": { "$ref": "#/$defs/Late.Derived" } } ])"));

  CVariant output;
  EXPECT_EQ(OK, Call("Test.LateExtends", R"({"data": {"a": "x", "b": true}})", output));
  ExpectVariantEq(ParseJson(R"({ "data": { "a": "x", "b": true, "shared": 2 } })"), output);

  // The derived type's own required property is enforced
  EXPECT_EQ(InvalidParams, Call("Test.LateExtends", R"({"data": {"a": "x"}})", output));
}

TEST_F(TestJSONServiceDescription, ReferenceWithLocalDefault)
{
  ASSERT_TRUE(CJSONServiceDescription::AddType(R"({"Level.T": {
    "type": "integer", "minimum": 0, "maximum": 10, "default": 5
  }})"));
  ASSERT_TRUE(AddTestMethod(
      "Test.Ref",
      R"([ { "name": "level", "schema": { "$ref": "#/$defs/Level.T", "default": 7 } } ])"));
  CJSONServiceDescription::ResolveReferences();

  // The parameter's own default overrides the referenced type's default
  CVariant output;
  EXPECT_EQ(OK, Call("Test.Ref", "{}", output));
  ExpectVariantEq(ParseJson(R"({ "level": 7 })"), output);

  // Constraints of the referenced type still apply, message text included
  EXPECT_EQ(InvalidParams, Call("Test.Ref", R"({"level": 12})", output));
  ExpectVariantEq(ParseJson(R"({
    "method": "Test.Ref",
    "stack": {
      "name": "level",
      "type": "integer",
      "message": "Value between 0 (inclusive) and 10 (inclusive) expected but 12 received"
    }
  })"),
                  output);

  // Resolving references again must not change behaviour
  CJSONServiceDescription::ResolveReferences();
  CJSONServiceDescription::ResolveReferences();
  EXPECT_EQ(OK, Call("Test.Ref", "{}", output));
  ExpectVariantEq(ParseJson(R"({ "level": 7 })"), output);
}

//! \brief ResolveReferences() walks the registered types, so a property of one is what it revisits
TEST_F(TestJSONServiceDescription, ReferenceWithLocalDefaultOnARegisteredType)
{
  ASSERT_TRUE(CJSONServiceDescription::AddType(R"({"Level.T": {
    "type": "integer", "minimum": 0, "maximum": 10, "default": 5
  }})"));
  ASSERT_TRUE(CJSONServiceDescription::AddType(R"({"Level.Holder": {
    "type": "object",
    "properties": { "level": { "$ref": "#/$defs/Level.T", "default": 7 } }
  }})"));
  ASSERT_TRUE(AddTestMethod(
      "Test.Holder",
      R"([ { "name": "data", "required": true, "schema": { "$ref": "#/$defs/Level.Holder" } } ])"));

  for (int resolutions = 1; resolutions <= 2; ++resolutions)
  {
    SCOPED_TRACE(resolutions);
    CJSONServiceDescription::ResolveReferences();

    CVariant output;
    EXPECT_EQ(OK, Call("Test.Holder", R"({"data": {}})", output));
    ExpectVariantEq(ParseJson(R"({ "data": { "level": 7 } })"), output);
    EXPECT_EQ(InvalidParams, Call("Test.Holder", R"({"data": {"level": 12}})", output));
  }
}

//! \brief A number's bounds hold whether the value arrives as an integer or with a fraction
TEST_F(TestJSONServiceDescription, ANumberBoundHoldsForAnIntegerValue)
{
  ASSERT_TRUE(AddTestMethod(
      "Test.Number",
      R"([ { "name": "n", "required": true, "schema": { "type": "number", "minimum": 0 } } ])"));

  CVariant output;
  EXPECT_EQ(OK, Call("Test.Number", R"({"n": 0})", output));
  EXPECT_EQ(OK, Call("Test.Number", R"({"n": 0.5})", output));
  EXPECT_EQ(InvalidParams, Call("Test.Number", R"({"n": -1.0})", output));
  const std::string asDouble{output["stack"]["message"].asString()};
  EXPECT_EQ(InvalidParams, Call("Test.Number", R"({"n": -1})", output));
  // a number's bounds are reported as numbers, the unbounded maximum included
  EXPECT_EQ(asDouble, output["stack"]["message"].asString());
  EXPECT_TRUE(asDouble.ends_with("but -1.000000 received")) << asDouble;
}

TEST_F(TestJSONServiceDescription, EnumParameter)
{
  ASSERT_TRUE(AddTestMethod(
      "Test.Enum",
      R"([ { "name": "mode", "schema": { "type": "string", "enum": ["one", "two"] } } ])"));

  // An enum type without an explicit default defaults to its first value
  CVariant output;
  EXPECT_EQ(OK, Call("Test.Enum", "{}", output));
  ExpectVariantEq(ParseJson(R"({ "mode": "one" })"), output);

  EXPECT_EQ(InvalidParams, Call("Test.Enum", R"({"mode": "three"})", output));
  ExpectVariantEq(ParseJson(R"({
    "method": "Test.Enum",
    "stack": {
      "name": "mode",
      "type": "string",
      "message": "Received value does not match any of the defined enum values"
    }
  })"),
                  output);
}

TEST_F(TestJSONServiceDescription, APropertyNameMatchesOnlyInItsOwnCase)
{
  ASSERT_TRUE(AddTestMethod("Test.Camel", R"([ { "name": "o", "required": true, "schema": {
      "type": "object",
      "properties": { "movieId": { "type": "integer" } },
      "additionalProperties": false } } ])"));

  CVariant output;
  EXPECT_EQ(OK, Call("Test.Camel", R"({"o": {"movieId": 3}})", output));
  EXPECT_EQ(InvalidParams, Call("Test.Camel", R"({"o": {"movieid": 3}})", output))
      << "a name in another case is an unexpected property, not the declared one";

  const CVariant schema{Introspect("Test.Camel")["methods"]["Test.Camel"]["params"][0]["schema"]};
  EXPECT_TRUE(schema["properties"].isMember("movieId"));
}

TEST_F(TestJSONServiceDescription, RequiredArrayMatchesMixedCaseProperties)
{
  ASSERT_TRUE(AddTestMethod("Test.Case", R"([ { "name": "o", "required": true, "schema": {
      "type": "object",
      "properties": { "MixedCase": { "type": "string" } },
      "required": ["MixedCase"] } } ])"));

  CVariant output;
  EXPECT_EQ(OK, Call("Test.Case", R"({"o": {"MixedCase": "v"}})", output));
  ExpectVariantEq(ParseJson(R"({ "o": { "MixedCase": "v" } })"), output);

  EXPECT_EQ(InvalidParams, Call("Test.Case", R"({"o": {}})", output));
  ExpectVariantEq(ParseJson(R"({
    "method": "Test.Case",
    "stack": {
      "name": "o",
      "type": "object",
      "property": { "name": "MixedCase", "type": "string" },
      "message": "Missing property"
    }
  })"),
                  output);
}

TEST_F(TestJSONServiceDescription, RequiredArrayNamingUnknownPropertyFailsParse)
{
  EXPECT_FALSE(AddTestMethod("Test.Bad", R"([ { "name": "o", "schema": {
      "type": "object",
      "properties": { "real": { "type": "string" } },
      "required": ["nonexistent"] } } ])"));
}

TEST_F(TestJSONServiceDescription, SchemaWithoutATypeAcceptsAnyValue)
{
  // An omitted "type" constrains nothing, which is how the schema spells a value of any
  // type - so leaving the keyword out has to parse rather than fail.
  ASSERT_TRUE(CJSONServiceDescription::AddMethod(R"({"Test.Any": {
    "type": "method", "description": "test", "transport": "Response", "permission": "ReadData",
    "params": [ { "name": "data", "schema": { "default": null } } ],
    "returns": {}
  }})",
                                                 StubMethod));

  CVariant output;
  EXPECT_EQ(OK, Call("Test.Any", R"({"data": "a string"})", output));
  ExpectVariantEq(ParseJson(R"({ "data": "a string" })"), output);

  EXPECT_EQ(OK, Call("Test.Any", R"({"data": 42})", output));
  ExpectVariantEq(ParseJson(R"({ "data": 42 })"), output);

  EXPECT_EQ(OK, Call("Test.Any", R"({"data": {"nested": [1, 2]}})", output));
  ExpectVariantEq(ParseJson(R"({ "data": { "nested": [1, 2] } })"), output);

  // Omitting it altogether falls back to the declared default
  EXPECT_EQ(OK, Call("Test.Any", "{}", output));
  ExpectVariantEq(ParseJson(R"({ "data": null })"), output);
}

TEST_F(TestJSONServiceDescription, SchemaWithAMalformedTypeStillFailsParse)
{
  // Absent is not the same as nonsense: a "type" that is neither a name nor a list of names
  // is a broken schema and must not be read as "any".
  EXPECT_FALSE(AddTestMethod("Test.BadType", R"([ { "name": "data", "schema": { "type": 5 } } ])"));
}

TEST_F(TestJSONServiceDescription, AnAllOfMemberThatIsNotAReferenceFailsParse)
{
  EXPECT_FALSE(CJSONServiceDescription::AddType(
      R"({"Bad.Compose": { "allOf": [ { "type": "object" } ] }})"));
}

TEST_F(TestJSONServiceDescription, PrintEmits2020Dialect)
{
  ASSERT_TRUE(CJSONServiceDescription::AddType(
      R"({"Print.Enum": { "type": "string", "enum": ["a", "b"] }})"));
  ASSERT_TRUE(CJSONServiceDescription::AddType(
      R"({"Print.Base": {
        "type": "object",
        "properties": { "p": { "type": "string" } },
        "required": ["p"]
      }})"));
  ASSERT_TRUE(CJSONServiceDescription::AddType(
      R"({"Print.Derived": {
        "allOf": [ { "$ref": "#/$defs/Print.Base" } ],
        "properties": { "q": { "type": "integer" } }
      }})"));
  ASSERT_TRUE(CJSONServiceDescription::AddType(
      R"({"Print.Union": { "anyOf": [
        { "type": "string" },
        { "type": "integer" }
      ] }})"));
  ASSERT_TRUE(AddTestMethod("Print.Method", R"([ { "name": "target", "required": true,
                    "description": "what to print",
                    "schema": { "$ref": "#/$defs/Print.Enum" } } ])"));
  CJSONServiceDescription::ResolveReferences();

  const CVariant result{Introspect()};

  const CVariant& types = result["$defs"];
  ASSERT_TRUE(types.isMember("Print.Enum"));

  ExpectVariantEq(ParseJson(R"(["a", "b"])"), types["Print.Enum"]["enum"]);
  EXPECT_FALSE(types["Print.Enum"].isMember("enums"));

  ExpectVariantEq(ParseJson(R"([ { "$ref": "#/$defs/Print.Base" } ])"),
                  types["Print.Derived"]["allOf"]);
  EXPECT_FALSE(types["Print.Derived"].isMember("extends"));

  ASSERT_TRUE(types["Print.Union"]["anyOf"].isArray());
  EXPECT_EQ(2U, types["Print.Union"]["anyOf"].size());
  EXPECT_FALSE(types["Print.Union"].isMember("type"));

  // Requiredness of properties is an array on the object, not a boolean
  ExpectVariantEq(ParseJson(R"(["p"])"), types["Print.Base"]["required"]);
  EXPECT_FALSE(types["Print.Base"]["properties"]["p"].isMember("required"));
  ExpectVariantEq(CVariant("Print.Base"), types["Print.Base"]["id"]);

  // Parameters are printed as content descriptors
  const CVariant& param = result["methods"]["Print.Method"]["params"][0];
  ExpectVariantEq(ParseJson(R"({
    "name": "target",
    "required": true,
    "description": "what to print",
    "schema": { "$ref": "#/$defs/Print.Enum" }
  })"),
                  param);
}

//! \brief The annotation is part of the contract, so it outlives suppressed descriptions
TEST_F(TestJSONServiceDescription, IntrospectReportsADeprecatedMethod)
{
  ASSERT_TRUE(AddTestMethod("Test.Old", "[]", R"("deprecated": true)"));
  ASSERT_TRUE(AddTestMethod("Test.New"));

  for (const bool descriptions : {true, false})
  {
    SCOPED_TRACE(descriptions ? "with descriptions" : "without descriptions");
    const CVariant methods{Introspect("", descriptions)["methods"]};

    ExpectVariantEq(CVariant(true), methods["Test.Old"]["deprecated"]);
    EXPECT_EQ(descriptions, methods["Test.Old"].isMember("description"));
    EXPECT_FALSE(methods["Test.New"].isMember("deprecated"));
  }
}

/*!
 A single property can carry the annotation without the whole type being deprecated, and a
 deprecated reference does not deprecate the type it refers to.
 */
TEST_F(TestJSONServiceDescription, IntrospectReportsADeprecatedProperty)
{
  ASSERT_TRUE(CJSONServiceDescription::AddType(R"({"Dep.Target": { "type": "integer" }})"));
  ASSERT_TRUE(CJSONServiceDescription::AddType(R"({"Dep.Thing": {
    "type": "object",
    "properties": {
      "old": { "type": "integer", "deprecated": true, "description": "Use new instead" },
      "new": { "type": "integer" },
      "oldReference": { "$ref": "#/$defs/Dep.Target", "deprecated": true },
      "newReference": { "$ref": "#/$defs/Dep.Target" }
    }
  }})"));
  CJSONServiceDescription::ResolveReferences();

  for (const bool descriptions : {true, false})
  {
    SCOPED_TRACE(descriptions ? "with descriptions" : "without descriptions");
    const CVariant types{Introspect("", descriptions)["$defs"]};
    const CVariant& properties{types["Dep.Thing"]["properties"]};

    ExpectVariantEq(CVariant(true), properties["old"]["deprecated"]);
    EXPECT_EQ(descriptions, properties["old"].isMember("description"));
    EXPECT_FALSE(properties["new"].isMember("deprecated"));
    ExpectVariantEq(CVariant(true), properties["oldReference"]["deprecated"]);
    ASSERT_TRUE(properties.isMember("new"));
    ASSERT_TRUE(properties.isMember("newReference"));
    EXPECT_FALSE(properties["newReference"].isMember("deprecated"));
    EXPECT_FALSE(types["Dep.Target"].isMember("deprecated"));
  }
}

/*!
 A notification is printed as written, so the types it refers to are found in its text, along
 with the types those refer to in turn.
 */
TEST_F(TestJSONServiceDescription, FilteredNotificationIncludesItsReferencedTypes)
{
  ASSERT_TRUE(CJSONServiceDescription::AddType(R"({"Note.Inner": { "type": "integer" }})"));
  ASSERT_TRUE(CJSONServiceDescription::AddType(R"({"Note.Outer": {
    "type": "object",
    "properties": { "inner": { "$ref": "#/$defs/Note.Inner" } }
  }})"));
  ASSERT_TRUE(CJSONServiceDescription::AddType(R"({"Note.Unused": { "type": "string" }})"));
  ASSERT_TRUE(CJSONServiceDescription::AddNotification(R"({"Note.OnThing": {
    "type": "notification",
    "description": "test",
    "params": [
      { "name": "sender", "required": true, "schema": { "type": "string" } },
      { "name": "data", "required": true, "schema": { "$ref": "#/$defs/Note.Outer" } }
    ],
    "returns": null
  }})"));
  CJSONServiceDescription::ResolveReferences();

  CVariant result;
  ASSERT_EQ(OK, CJSONServiceDescription::Print(result, &m_transport, &m_client, true, true, false,
                                               "Note.OnThing", "notification"));

  EXPECT_TRUE(result["notifications"].isMember("Note.OnThing"));
  EXPECT_TRUE(result["$defs"].isMember("Note.Outer"));
  EXPECT_TRUE(result["$defs"].isMember("Note.Inner"));
  EXPECT_FALSE(result["$defs"].isMember("Note.Unused"));
}
