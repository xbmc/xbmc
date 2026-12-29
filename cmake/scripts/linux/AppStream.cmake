set(appstream_template ${CMAKE_SOURCE_DIR}/tools/Linux/kodi.metainfo.xml.in)
set(appstream_po_dir ${CMAKE_SOURCE_DIR}/tools/Linux/translations)
file(GLOB appstream_catalogs CONFIGURE_DEPENDS ${appstream_po_dir}/*.po)

if(appstream_catalogs)
  find_package(PythonInterpreter REQUIRED ${SEARCH_QUIET})
  set(appstream_msgfmt_hints)
  if(NATIVEPREFIX)
    set(appstream_msgfmt_hints HINTS "${NATIVEPREFIX}/bin")
  endif()
  find_program(MSGFMT_EXECUTABLE NAMES msgfmt ${appstream_msgfmt_hints} REQUIRED)
  set(appstream_build_dir ${CMAKE_BINARY_DIR}/${CORE_BUILD_DIR}/appstream)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
               ${appstream_po_dir}/fill_keywords.py
               ${appstream_po_dir}/its/kodi-metainfo.its
               ${appstream_po_dir}/its/kodi-metainfo.loc)
  file(MAKE_DIRECTORY ${appstream_build_dir})
  configure_file(${appstream_template}
                 ${appstream_build_dir}/source.metainfo.xml.in COPYONLY)
  set(appstream_languages)
  foreach(catalog IN LISTS appstream_catalogs)
    get_filename_component(language ${catalog} NAME_WE)
    list(APPEND appstream_languages ${language})
    configure_file(${catalog} ${appstream_build_dir}/${language}.po COPYONLY)
  endforeach()
  string(JOIN " " appstream_languages ${appstream_languages})
  file(WRITE ${appstream_build_dir}/LINGUAS "${appstream_languages}\n")
  execute_process(COMMAND ${CMAKE_COMMAND} -E env
                          "GETTEXTDATADIRS=${appstream_po_dir}"
                          ${MSGFMT_EXECUTABLE} --xml --language=KodiMetaInfo
                          --template=${appstream_build_dir}/source.metainfo.xml.in
                          -d ${appstream_build_dir}
                          -o -
                  COMMAND ${PYTHON_EXECUTABLE} ${appstream_po_dir}/fill_keywords.py
                  OUTPUT_FILE ${appstream_build_dir}/kodi.metainfo.xml.in
                  COMMAND_ERROR_IS_FATAL ANY)
  set(appstream_template ${appstream_build_dir}/kodi.metainfo.xml.in)
endif()

configure_file(${appstream_template} ${CORE_BUILD_DIR}/${APP_PACKAGE}.metainfo.xml @ONLY)
