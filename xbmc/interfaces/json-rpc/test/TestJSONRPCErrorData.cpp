/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JSONRPCTestUtils.h"
#include "ServiceBroker.h"
#include "interfaces/json-rpc/JSONRPC.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"

#include <string>

#include <gtest/gtest.h>

using namespace JSONRPC;

namespace
{
JSONRPC_STATUS FailWithTarget(const CVariant& parameterObject, CVariant& result)
{
  result["partial"] = true;
  return Fail(result, FailedToExecute, Reason::NothingPlaying, Target("playlist", "audio"));
}

JSONRPC_STATUS FailWithoutTarget(const CVariant& parameterObject, CVariant& result)
{
  return Fail(result, Unavailable, Reason::Unreachable);
}

JSONRPC_STATUS FailUnderAnotherStatus(const CVariant& parameterObject, CVariant& result)
{
  return Fail(result, NotFound, Reason::Unreachable);
}

JSONRPC_STATUS FailWithStatusAlone(const CVariant& parameterObject, CVariant& result)
{
  result["partial"] = true;
  return FailedToExecute;
}

unsigned int unwritableCalls{0};

JSONRPC_STATUS ReturnUnwritableText(const CVariant& parameterObject, CVariant& result)
{
  ++unwritableCalls;
  result = std::string(1, static_cast<char>(0xFF));
  return OK;
}

JSONRPC_STATUS FailWithUnwritableData(const CVariant& parameterObject, CVariant& result)
{
  return Fail(result, FailedToExecute, Reason::Unreachable,
              Target("file", std::string(1, static_cast<char>(0xFF))));
}

class CAllCapabilityTransport : public ITransportLayer
{
public:
  bool PrepareDownload(const char* path, CVariant& details, std::string& protocol) override
  {
    return false;
  }
  bool Download(const char* path, CVariant& result) override { return false; }
  int GetCapabilities() override { return TRANSPORT_LAYER_CAPABILITY_ALL; }
};

class CAllPermissionClient : public IClient
{
public:
  int GetPermissionFlags() override { return OPERATION_PERMISSION_ALL; }
  int GetAnnouncementFlags() override { return 0; }
  bool SetAnnouncementFlags(int flags) override { return true; }
};
} // namespace

class TestJSONRPCErrorData : public JSONServiceDescriptionTestBase
{
protected:
  static bool AddTestMethod(const std::string& name,
                            const std::string& params,
                            JSONRPC::MethodCall::Handler handler)
  {
    return CJSONServiceDescription::AddMethod(
        R"({")" + name +
            R"(": {"type": "method", "description": "test", "transport": "Response",
                   "permission": "ReadData", "returns": "string", "params": )" +
            params + "}}",
        handler);
  }

  CVariant Call(const std::string& request)
  {
    CVariant response;
    EXPECT_TRUE(CJSONVariantParser::Parse(CJSONRPC::MethodCall(request, &m_transport, &m_client),
                                          response));
    return response;
  }

  CVariant Respond(const std::string& name, JSONRPC::MethodCall::Handler handler)
  {
    EXPECT_TRUE(AddTestMethod("Test." + name, "[]", handler));
    return Call(R"({"jsonrpc": "2.0", "method": "Test.)" + name + R"(", "id": 1})");
  }

  CAllCapabilityTransport m_transport;
  CAllPermissionClient m_client;
};

//! \brief A handler failing for a reason answers with the status it names and the reason in data
TEST_F(TestJSONRPCErrorData, AReasonAndItsTargetReachErrorData)
{
  const CVariant response = Respond("FailWithTarget", FailWithTarget);

  EXPECT_EQ(FailedToExecute, response["error"]["code"].asInteger());
  const CVariant& data = response["error"]["data"];
  EXPECT_EQ("nothing-playing", data["reason"].asString());
  EXPECT_EQ("audio", data["target"]["playlist"].asString());
  EXPECT_FALSE(data.isMember("partial")) << ToJson(data);
}

TEST_F(TestJSONRPCErrorData, AReasonWithoutATargetOmitsIt)
{
  const CVariant response = Respond("FailWithoutTarget", FailWithoutTarget);

  EXPECT_EQ(Unavailable, response["error"]["code"].asInteger());
  EXPECT_EQ("unreachable", response["error"]["data"]["reason"].asString());
  EXPECT_FALSE(response["error"]["data"].isMember("target"));
}

//! \brief A reason is not tied to one status
TEST_F(TestJSONRPCErrorData, TheSameReasonCanComeWithAnotherStatus)
{
  const CVariant response = Respond("FailUnderAnotherStatus", FailUnderAnotherStatus);

  EXPECT_EQ(NotFound, response["error"]["code"].asInteger());
  EXPECT_EQ("unreachable", response["error"]["data"]["reason"].asString());
}

//! \brief A status alone still fails the call, and what the handler had written stays private
TEST_F(TestJSONRPCErrorData, AStatusAloneCarriesNoData)
{
  const CVariant response = Respond("FailWithStatusAlone", FailWithStatusAlone);

  EXPECT_EQ(FailedToExecute, response["error"]["code"].asInteger());
  EXPECT_FALSE(response["error"].isMember("data")) << ToJson(response);
}

TEST_F(TestJSONRPCErrorData, UnwritableResultsAndErrorDataReturnInternalErrors)
{
  ASSERT_TRUE(AddTestMethod("Test.Unwritable", "[]", ReturnUnwritableText));
  ASSERT_TRUE(AddTestMethod("Test.UnwritableError", "[]", FailWithUnwritableData));
  auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const bool compact = settings->m_jsonOutputCompact;
  for (bool outputCompact : {true, false})
  {
    settings->m_jsonOutputCompact = outputCompact;
    for (const std::string method : {"Test.Unwritable", "Test.UnwritableError"})
    {
      SCOPED_TRACE(method);
      SCOPED_TRACE(outputCompact);
      const CVariant response =
          Call(R"({"jsonrpc":"2.0","method":")" + method + R"(","id":"reply-\u0000\u00e9"})");
      EXPECT_EQ("2.0", response["jsonrpc"].asString());
      EXPECT_EQ(std::string("reply-\0\xc3\xa9", 9), response["id"].asString());
      EXPECT_EQ(InternalError, response["error"]["code"].asInteger());
      EXPECT_EQ("Internal error.", response["error"]["message"].asString());
      EXPECT_FALSE(response["error"].isMember("data"));
      EXPECT_FALSE(response.isMember("result"));
    }
  }
  settings->m_jsonOutputCompact = compact;
}

TEST_F(TestJSONRPCErrorData, UnwritableNotificationResultsRemainSilent)
{
  ASSERT_TRUE(CJSONServiceDescription::AddMethod(
      R"("Test.Unwritable": {"type":"method", "transport":"Response",
                            "permission":"ControlNotify", "params":[], "returns":"string"})",
      ReturnUnwritableText));
  unwritableCalls = 0;
  for (
      const std::string request :
      {R"({"jsonrpc":"2.0","method":"Test.Unwritable"})",
       R"([{"jsonrpc":"2.0","method":"Test.Unwritable"},{"jsonrpc":"2.0","method":"Test.Unwritable"}])"})
  {
    EXPECT_TRUE(CJSONRPC::MethodCall(request, &m_transport, &m_client).empty());
  }
  EXPECT_EQ(3u, unwritableCalls);
}

//! \brief The validator's data is unchanged by reasons
TEST_F(TestJSONRPCErrorData, TheValidatorStillDescribesInvalidParams)
{
  ASSERT_TRUE(AddTestMethod(
      "Test.Params", R"([{"name": "value", "required": true, "schema": {"type": "integer"}}])",
      FailWithStatusAlone));

  const CVariant response =
      Call(R"({"jsonrpc": "2.0", "method": "Test.Params", "params": {"value": "x"}, "id": 1})");

  EXPECT_EQ(InvalidParams, response["error"]["code"].asInteger());
  EXPECT_EQ("Test.Params", response["error"]["data"]["method"].asString());
}
