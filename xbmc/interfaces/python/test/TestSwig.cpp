/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "../swig.h"

#include <gtest/gtest.h>

using namespace PythonBindings;

TEST(TestSwig, UnicodeConversion)
{
  const bool initialize = !Py_IsInitialized();
  if (initialize)
    Py_Initialize();
  const PyGILState_STATE state = PyGILState_Ensure();

  std::string value;
  PyObject* surrogate = PyUnicode_FromOrdinal(0xD83D);
  EXPECT_THROW(PyXBMCGetUnicodeString(value, surrogate), XBMCAddon::WrongTypeException);
  EXPECT_EQ(nullptr, PyErr_Occurred());
  Py_DECREF(surrogate);

  PyObject* text = PyUnicode_FromStringAndSize("a\0b", 3);
  EXPECT_NO_THROW(PyXBMCGetUnicodeString(value, text));
  EXPECT_EQ("a", value);
  Py_DECREF(text);

  PyGILState_Release(state);
  if (initialize)
    Py_FinalizeEx();
}

TEST(TestSwig, TypeConversion)
{
  EXPECT_TRUE(isParameterRightType("p.XBMCAddon::xbmcgui::ListItem","p.XBMCAddon::xbmcgui::ListItem","XBMCAddon::xbmc::"));
  EXPECT_TRUE(isParameterRightType("p.XBMCAddon::xbmc::PlayList","p.PlayList","XBMCAddon::xbmc::"));
  EXPECT_TRUE(isParameterRightType("p.PlayList","p.XBMCAddon::xbmc::PlayList","XBMCAddon::xbmc::"));
}

