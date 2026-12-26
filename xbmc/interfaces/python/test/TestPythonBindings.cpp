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

#include "ServiceBroker.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIControlGroup.h"
#include "guilib/GUIWindow.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/test/TestGUIStubs.h"
#include "interfaces/python/AddonPythonInvoker.h"
#include "interfaces/python/LanguageHook.h"
#ifdef HAS_WEB_INTERFACE
#include "network/httprequesthandler/python/HTTPPythonWsgiInvoker.h"
#endif

#include <memory>
#include <string>

#include <gtest/gtest.h>

namespace
{

// on failure the traceback goes to stderr
bool RunPy(const char* code)
{
  return PyRun_SimpleString(code) == 0;
}

struct ScopedTestGui
{
  ScopedTestGui()
  {
    CServiceBroker::RegisterWinSystem(&winSystem);
    gui = std::make_unique<KODI::GUILIB::TEST::CTestGUIComponent>(
        KODI::GUILIB::TEST::CTestGUIComponent::InfoManager::WITH);
  }
  ~ScopedTestGui()
  {
    // CGUIWindowManager::DeInitialize locks the gfx context, so the window system outlives the GUI
    gui.reset();
    CServiceBroker::UnregisterWinSystem();
  }

  KODI::GUILIB::TEST::CTestWinSystem winSystem;
  std::unique_ptr<KODI::GUILIB::TEST::CTestGUIComponent> gui;
};

class TestPythonBindings : public ::testing::Test
{
protected:
  static void SetUpTestSuite()
  {
    CAddonPythonInvoker::GlobalInitializeModules();
#ifdef HAS_WEB_INTERFACE
    CHTTPPythonWsgiInvoker::GlobalInitializeModules();
#endif

    PyConfig config;
    PyConfig_InitPythonConfig(&config);
#if defined(TARGET_WINDOWS)
    // same stdlib location init_emu_environ hands the running app
    const std::string home = CSpecialProtocol::TranslatePath("special://xbmc/system/python");
    PyConfig_SetBytesString(&config, &config.home, home.c_str());
#endif
    const PyStatus status = Py_InitializeFromConfig(&config);
    PyConfig_Clear(&config);

    // a failed init leaves no usable interpreter; the tests skip rather than run in that process state
    s_pythonUp = !PyStatus_Exception(status);
    // first import must run in the main interpreter: the binding types are created once per process and the main interpreter is the one never destroyed
    // all of them are imported, as the XBPython constructor does: they share template functions, each of which needs the module that the linker took it from
    if (s_pythonUp)
      s_mainImportOk = RunPy("import xbmc, xbmcgui, xbmcplugin, xbmcaddon, xbmcvfs, xbmcdrm\n"
#ifdef HAS_WEB_INTERFACE
                             "import xbmcwsgi\n"
#endif
      );
  }

  // no TearDownTestSuite: Py_Finalize would destroy the process-wide binding types
  static bool s_pythonUp;
  static bool s_mainImportOk;
};

bool TestPythonBindings::s_pythonUp = false;
bool TestPythonBindings::s_mainImportOk = false;

TEST_F(TestPythonBindings, ImportModules)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  EXPECT_TRUE(s_mainImportOk);
}

// there is no window system in this environment, so every object a test calls methods on must be offscreen
TEST_F(TestPythonBindings, DirectConstructWithKwargs)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
li = xbmcgui.ListItem('direct', offscreen=True)
assert li.getLabel() == 'direct', li.getLabel()
)py"));
}

// construction happens in tp_new, which drops keyword arguments when retrying for a subclass, so offscreen must be positional here
TEST_F(TestPythonBindings, SubclassExtraKwargs)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
class Item(xbmcgui.ListItem):
    def __init__(self, label, label2, path, offscreen, extra=None):
        super().__init__(label, label2, path, offscreen)
        self.extra = extra
li = Item('sub', '', '', True, extra=7)
assert li.getLabel() == 'sub', li.getLabel()
assert li.extra == 7
)py"));
}

// a class defined in Python sets its own class attributes; the wrapped types still refuse them
TEST_F(TestPythonBindings, SubclassSetsClassAttributes)
{
#if PY_VERSION_HEX < 0x030A0000
  GTEST_SKIP() << "the wrapped types are told apart by Py_TPFLAGS_IMMUTABLETYPE, which is 3.10+";
#else
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmc
class Watcher(xbmc.Player):
    stops = 0
Watcher.stops += 1
Watcher.extra = 'set'
assert Watcher.stops == 1 and Watcher.extra == 'set'
try:
    xbmc.Player.stops = 1
except AttributeError:
    pass
else:
    raise AssertionError('xbmc.Player took a class attribute')
)py"));
#endif
}

// the service addon idiom: an __init__ that never calls super() must still yield a constructed C++ object
TEST_F(TestPythonBindings, SubclassNeverCallsSuper)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
class A(xbmcgui.Action):
    def __init__(self):
        pass
a = A()
assert a.getId() == -1, a.getId()
)py"));
}

TEST_F(TestPythonBindings, NoneInsideContainers)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
li = xbmcgui.ListItem('none-in-containers', '', '', True)

li.setArt({'thumb': 'a.png', 'poster': None})
assert li.getArt('thumb') == 'a.png', li.getArt('thumb')
assert li.getArt('poster') == '', repr(li.getArt('poster'))

li.setProperties({'alpha': '1', 'beta': None})
assert li.getProperty('beta') == '', repr(li.getProperty('beta'))

li.setCast([{'name': 'A', 'role': 'B', 'thumbnail': None}])
li.setInfo('video', {'title': 'x', 'plot': None})

li.getVideoInfoTag().setStudios(['a', None])
)py"));
}

TEST_F(TestPythonBindings, BytesAsString)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import pickle
import xbmcgui
li = xbmcgui.ListItem('bytes-as-string', '', '', True)

li.setProperty('ascii', b'plain')
assert li.getProperty('ascii') == 'plain', repr(li.getProperty('ascii'))

li.setProperty('utf8', 'caf\u00e9'.encode('utf-8'))
assert li.getProperty('utf8') == 'caf\u00e9', repr(li.getProperty('utf8'))

# What add-ons storing a pickle actually pass: protocol 0 is text, which
# Python 3 hands back as bytes
blob = pickle.dumps({'a': 1}, protocol=0)
li.setProperty('pickle', blob)
assert pickle.loads(li.getProperty('pickle').encode('utf-8')) == {'a': 1}

# As a dict value, which goes through the same conversion
li.setProperties({'alpha': '1', 'beta': b'two'})
assert li.getProperty('beta') == 'two', repr(li.getProperty('beta'))

# Bytes that are not text are refused rather than stored
try:
    li.setProperty('binary', b'\xff\xfe')
except TypeError:
    pass
else:
    raise AssertionError('binary bytes were accepted')
)py"));
}

TEST_F(TestPythonBindings, FileContextManager)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmcvfs
p = 'special://temp/swig-ctx.txt'
with xbmcvfs.File(p, 'w') as f:
    f.write('hello')
with xbmcvfs.File(p) as f:
    assert f.read() == 'hello', repr(f.read())
xbmcvfs.delete(p)
)py"));
}

// an xbmc type passed through an xbmcgui-obtained object crosses the shared type table
TEST_F(TestPythonBindings, CrossModule)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmc, xbmcgui
li = xbmcgui.ListItem('cast', '', '', True)
tag = li.getVideoInfoTag()
assert isinstance(tag, xbmc.InfoTagVideo)
tag.setCast([xbmc.Actor('a', 'lead'), xbmc.Actor('b')])
)py"));
}

// python owns each object in a returned list
TEST_F(TestPythonBindings, ListElementsAreOwned)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmc, xbmcgui
li = xbmcgui.ListItem('owned', '', '', True)
tag = li.getVideoInfoTag()
assert tag.thisown
tag.setCast([xbmc.Actor('a', 'lead'), xbmc.Actor('b')])
actors = tag.getActors()
assert [a.getName() for a in actors] == ['a', 'b'], [a.getName() for a in actors]
assert all(a.thisown for a in actors), [a.thisown for a in actors]
del li, tag
assert actors[0].getRole() == 'lead', actors[0].getRole()
del actors
)py"));
}

// PyType_Ready mirrors tp_init into the class dict as a wrapper_descriptor; autodoc's constructor docstring injection replaces it with a method_descriptor that runs a second construction
TEST_F(TestPythonBindings, NoInitInjection)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmc, xbmcaddon, xbmcdrm, xbmcgui, xbmcvfs
for cls in (xbmcgui.ListItem, xbmcgui.Action, xbmcgui.Window, xbmcgui.Dialog,
            xbmc.Actor, xbmcvfs.File, xbmcvfs.Stat, xbmcaddon.Addon,
            xbmcdrm.CryptoSession):
    kind = type(vars(cls)['__init__']).__name__
    assert kind == 'wrapper_descriptor', (cls, kind)
assert xbmcgui.ListItem.setLabel.__doc__
)py"));
}

// two live sub-interpreters: unpatched SWIG re-creates the builtin types per interpreter and repoints the process-wide clientdata (swig/swig#3535)
TEST_F(TestPythonBindings, TwoSubInterpreters)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  PyThreadState* mainState = PyThreadState_Get();

  PyThreadState* first = Py_NewInterpreter();
  ASSERT_NE(first, nullptr);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
li = xbmcgui.ListItem('first', '', '', True)
assert li.getLabel() == 'first'
)py"));

  PyThreadState_Swap(mainState);
  PyThreadState* second = Py_NewInterpreter();
  ASSERT_NE(second, nullptr);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
li = xbmcgui.ListItem('second', '', '', True)
assert li.getLabel() == 'second'
del li
)py"));
  Py_EndInterpreter(second);

  PyThreadState_Swap(first);
  EXPECT_TRUE(RunPy(R"py(
li2 = xbmcgui.ListItem('again', '', '', True)
assert li2.getLabel() == 'again'
assert type(li2) is type(li)
del li, li2
)py"));
  Py_EndInterpreter(first);

  PyThreadState_Swap(mainState);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
assert xbmcgui.ListItem('main', '', '', True).getLabel() == 'main'
)py"));
}

// shared types must take process-wide method-cache tags; Player.__init__ consults the metatype first, so base and metatype count too (xbmc/xbmc#29309)
TEST_F(TestPythonBindings, SharedTypesImmutable)
{
#if PY_VERSION_HEX < 0x030A0000
  GTEST_SKIP() << "Py_TPFLAGS_IMMUTABLETYPE is 3.10+";
#else
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  PyThreadState* mainState = PyThreadState_Get();

  PyThreadState* sub = Py_NewInterpreter();
  ASSERT_NE(sub, nullptr);
  EXPECT_TRUE(RunPy(R"py(
import xbmc, xbmcgui
IMMUTABLE = 1 << 8
for cls in (xbmc.Player, xbmc.Monitor, xbmcgui.WindowXMLDialog):
    for t in (type(cls), *cls.__mro__):
        assert t.__flags__ & IMMUTABLE, t
)py"));
  Py_EndInterpreter(sub);
  PyThreadState_Swap(mainState);
#endif
}

// controls returned through KODI_DYNAMIC_RETURN own a reference and stay valid after their owner is gone
TEST_F(TestPythonBindings, ReturnedControlsAreOwned)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);

  ScopedTestGui testGui;
  auto* window = new CGUIWindow(5000, "");
  window->AddControl(new CGUIControlGroup(5000, 50, 10, 20, 30, 40));
  CServiceBroker::GetGUI()->GetWindowManager().Add(window);

  PyThreadState* mainState = PyThreadState_Get();
  PyThreadState* sub = Py_NewInterpreter();
  ASSERT_NE(sub, nullptr);

  XBMCAddon::AddonClass::Ref<XBMCAddon::Python::PythonLanguageHook> hook(
      new XBMCAddon::Python::PythonLanguageHook(sub->interp));
  hook->RegisterMe();

  const bool ok = RunPy(R"py(
import xbmcgui

c = xbmcgui.Window(5000).getControl(50)
assert isinstance(c, xbmcgui.ControlGroup), type(c)
assert c.thisown
assert c.getId() == 0, c.getId()
assert (c.getX(), c.getY()) == (10, 20), (c.getX(), c.getY())
del c

w = xbmcgui.Window(5000)
try:
    c1 = w.getControl(50)
    c2 = w.getControl(50)
    assert c1.thisown and c2.thisown
    assert c1.getId() == 50 and c2.getId() == 50
    del c1
    assert c2.getId() == 50, c2.getId()
finally:
    del w
assert c2.getId() == 0, c2.getId()
assert (c2.getX(), c2.getY()) == (10, 20), (c2.getX(), c2.getY())
del c2

cl = xbmcgui.ControlList(0, 0, 100, 100)
s1 = cl.getSpinControl()
s2 = cl.getSpinControl()
assert isinstance(s1, xbmcgui.ControlSpin), type(s1)
assert s1.thisown and s2.thisown
del s1, cl
assert (s2.getX(), s2.getY()) == (65, 85), (s2.getX(), s2.getY())
del s2
)py");

  PyErr_Clear();
  Py_EndInterpreter(sub);
  EXPECT_FALSE(hook->HasRegisteredAddonClasses());
  hook->UnregisterMe();
  PyThreadState_Swap(mainState);
  EXPECT_TRUE(ok);
}

} // namespace
