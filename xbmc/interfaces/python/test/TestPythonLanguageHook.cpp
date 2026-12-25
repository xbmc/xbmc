/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// clang-format off
// python.h should always be included first before any other includes
#include <Python.h>
// clang-format on

#include "interfaces/legacy/AddonClass.h"
#include "interfaces/python/LanguageHook.h"

#include <gtest/gtest.h>

namespace
{

class CTrackedAddonClass : public XBMCAddon::AddonClass
{
public:
  explicit CTrackedAddonClass(bool& deleted) : m_deleted(deleted) {}
  ~CTrackedAddonClass() override
  {
    deallocating();
    m_deleted = true;
  }

private:
  bool& m_deleted;
};

} // namespace

TEST(TestPythonLanguageHook, DuplicateRegistrationIsRefCounted)
{
  XBMCAddon::AddonClass::Ref<XBMCAddon::Python::PythonLanguageHook> hook(
      new XBMCAddon::Python::PythonLanguageHook(nullptr));

  bool deleted = false;
  XBMCAddon::AddonClass::Ref<CTrackedAddonClass> obj(new CTrackedAddonClass(deleted));

  hook->RegisterAddonClassInstance(obj.get());
  hook->RegisterAddonClassInstance(obj.get());
  EXPECT_TRUE(hook->HasRegisteredAddonClassInstance(obj.get()));
  EXPECT_TRUE(hook->HasRegisteredAddonClasses());

  CTrackedAddonClass* raw = obj.get();
  obj.reset();
  EXPECT_FALSE(deleted);

  hook->UnregisterAddonClassInstance(raw);
  EXPECT_TRUE(hook->HasRegisteredAddonClassInstance(raw));
  EXPECT_TRUE(hook->HasRegisteredAddonClasses());
  EXPECT_FALSE(deleted);

  hook->UnregisterAddonClassInstance(raw);
  EXPECT_FALSE(hook->HasRegisteredAddonClassInstance(raw));
  EXPECT_FALSE(hook->HasRegisteredAddonClasses());
  EXPECT_TRUE(deleted);
}

TEST(TestPythonLanguageHook, UnregisterUnknownInstanceIsNoOp)
{
  XBMCAddon::AddonClass::Ref<XBMCAddon::Python::PythonLanguageHook> hook(
      new XBMCAddon::Python::PythonLanguageHook(nullptr));

  bool deleted = false;
  XBMCAddon::AddonClass::Ref<CTrackedAddonClass> obj(new CTrackedAddonClass(deleted));

  hook->UnregisterAddonClassInstance(obj.get());
  EXPECT_FALSE(hook->HasRegisteredAddonClassInstance(obj.get()));
  EXPECT_FALSE(hook->HasRegisteredAddonClasses());
  EXPECT_FALSE(deleted);
}
