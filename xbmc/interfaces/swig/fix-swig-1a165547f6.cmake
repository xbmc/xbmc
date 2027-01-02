# Backports swig/swig 1a165547f6 (after 4.5.1) to the generated wrappers: an
# instance of a heap type holds a reference on its type, which the type's
# tp_dealloc must release after freeing the instance. As generated, the
# deallocs don't, so a Python subclass of a binding class is never freed
# (xbmc/xbmc#30869).

cmake_policy(SET CMP0007 NEW)

# Patched pattern verified against these exact releases only
set(_verified 4.5.0 4.5.1)
list(FIND _verified "${SWIG_VERSION}" _idx)
if(_idx EQUAL -1)
  message(FATAL_ERROR "fix-swig-1a165547f6.cmake: SWIG ${SWIG_VERSION} is unverified. "
                      "Re-verify the pattern, then add the version to _verified.")
endif()

file(READ "${FILE}" _content)

# a SWIG patched with the fix, or a file this script already rewrote
string(FIND "${_content}" "SWIG_PyType_DeallocRelease" _fixed)
if(NOT _fixed EQUAL -1)
  return()
endif()

# one replacement per call: the C code is full of semicolons, so no lists
function(replace_once from to)
  string(FIND "${_content}" "${from}" _first)
  string(FIND "${_content}" "${from}" _last REVERSE)
  if(_first EQUAL -1 OR NOT _first EQUAL _last)
    message(FATAL_ERROR "fix-swig-1a165547f6.cmake: a dealloc pattern does not match exactly once in ${FILE}")
  endif()
  string(REPLACE "${from}" "${to}" _content "${_content}")
  set(_content "${_content}" PARENT_SCOPE)
endfunction()

# the helper after the refcount macros, then the start and end of each dealloc
replace_once("# define SWIG_Py_XDECREF Py_XDECREF
#endif
"
"# define SWIG_Py_XDECREF Py_XDECREF
#endif

SWIGINTERN void
SWIG_PyType_DeallocRelease(PyTypeObject *type) {
#if defined(SWIG_HEAPTYPES) && PY_VERSION_HEX >= 0x03080000
  SWIG_Py_DECREF((PyObject *)type);
#else
  (void)type;
#endif
}
")
replace_once("SwigPyObject_dealloc(PyObject *v)
{
  SwigPyObject *sobj = (SwigPyObject *) v;
"
"SwigPyObject_dealloc(PyObject *v)
{
  SwigPyObject *sobj = (SwigPyObject *) v;
  PyTypeObject *tp = Py_TYPE(v);
")
replace_once("  SWIG_Py_XDECREF(sobj->swigdict);
  PyObject_Free(v);
}"
"  SWIG_Py_XDECREF(sobj->swigdict);
  PyObject_Free(v);
  SWIG_PyType_DeallocRelease(tp);
}")
replace_once("SwigPyPacked_dealloc(PyObject *v)
{
  if (SwigPyPacked_Check(v)) {
    SwigPyPacked *sobj = (SwigPyPacked *) v;
    free(sobj->pack);
  }
  PyObject_Free(v);
}"
"SwigPyPacked_dealloc(PyObject *v)
{
  PyTypeObject *tp = Py_TYPE(v);
  if (SwigPyPacked_Check(v)) {
    SwigPyPacked *sobj = (SwigPyPacked *) v;
    free(sobj->pack);
  }
  PyObject_Free(v);
  SWIG_PyType_DeallocRelease(tp);
}")
replace_once("SwigPyStaticVar_dealloc(PyDescrObject *descr) {
  PyObject_GC_UnTrack(descr);
  SWIG_Py_XDECREF((PyObject *)PyDescr_TYPE(descr));
  SWIG_Py_XDECREF((PyObject *)PyDescr_NAME(descr));
  PyObject_GC_Del(descr);
}"
"SwigPyStaticVar_dealloc(PyDescrObject *descr) {
  PyTypeObject *tp = Py_TYPE((PyObject *)descr);
  PyObject_GC_UnTrack(descr);
  SWIG_Py_XDECREF((PyObject *)PyDescr_TYPE(descr));
  SWIG_Py_XDECREF((PyObject *)PyDescr_NAME(descr));
  PyObject_GC_Del(descr);
  SWIG_PyType_DeallocRelease(tp);
}")
replace_once("  SwigPyObject *sobj;
  sobj = (SwigPyObject *)a;
"
"  SwigPyObject *sobj;
  PyTypeObject *tp = Py_TYPE(a);
  sobj = (SwigPyObject *)a;
")
replace_once("  if (PyType_IS_GC(Py_TYPE(a))) {
    PyObject_GC_Del(a);
  } else {
    PyObject_Free(a);
  }
}"
"  if (PyType_IS_GC(tp)) {
    PyObject_GC_Del(a);
  } else {
    PyObject_Free(a);
  }
  SWIG_PyType_DeallocRelease(tp);
}")

file(WRITE "${FILE}" "${_content}")
