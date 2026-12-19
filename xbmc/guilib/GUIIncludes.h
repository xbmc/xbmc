/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "SkinMapManager.h"
#include "interfaces/info/InfoBool.h"
#include "utils/XBMCTinyXML2.h"

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// forward definitions
namespace INFO
{
  class CSkinVariableString;
}

class CGUIIncludes
{
public:
  CGUIIncludes();
  ~CGUIIncludes();

  /*!
   \brief Clear all include components (defaults, constants, variables, expressions, includes and maps)
  */
  void Clear();

  /*!
   \brief Load all include components (defaults, constants, variables, expressions, includes and maps)
   from the main entrypoint \code{file}. Flattens nested expressions and expressions in variable
   conditions after loading all other included files.

   \param file the file to load
  */
  void Load(const std::string &file);

  /*!
   \brief Resolve all include components (defaults, constants, variables, expressions and includes)
   for the given \code{node}. Place the conditions specified for <include> elements in \code{includeConditions}.

   \param node the node from where we start to resolve the include components
   \param includeConditions a map that holds the conditions for resolved includes
   */
  void Resolve(tinyxml2::XMLElement* node,
               std::map<INFO::InfoPtr, bool>* includeConditions = nullptr);

  /*!
   \brief Create a skin variable for the given \code{name} within the given \code{context}.

   \param name the name of the skin variable
   \param context the context where the variable is created in
   \return skin variable
   */
  const INFO::CSkinVariableString* CreateSkinVariable(const std::string& name, int context);

  /*!
   \brief Look up a value in a skin-defined map.
   \param mapName  the skin-defined map name
   \param key      the raw infolabel value to look up
   \return mapped display string, or \p key unchanged if no mapping exists
  */
  std::string LookupSkinMap(std::string_view mapName, std::string_view key) const;

private:
  enum ResolveParamsResult
  {
    NO_PARAMS_FOUND,
    PARAMS_RESOLVED,
    SINGLE_UNDEFINED_PARAM_RESOLVED
  };

  /*!
   \brief Load all include components (defaults, constants, variables, expressions, includes and maps)
   from the given \code{file}.

   \param file the file to load
   \return true if the file was loaded otherwise false
  */
  bool Load_Internal(const std::string &file);

  bool HasLoaded(const std::string &file) const;

  void LoadDefaults(const tinyxml2::XMLElement* node);
  void LoadIncludes(const tinyxml2::XMLElement* node);
  void LoadVariables(const tinyxml2::XMLElement* node);
  void LoadConstants(const tinyxml2::XMLElement* node);
  void LoadExpressions(const tinyxml2::XMLElement* node);

  /*!
   \brief Load all <map> elements from the given XML node.
   \param node the root element of an includes file
  */
  void LoadMaps(const tinyxml2::XMLElement* node);

  /*!
   \brief Resolve all expressions containing other expressions to a single evaluatable expression.
  */
  void FlattenExpressions();

  /*!
   \brief Expand any expressions nested in this expression.

   \param expression the expression to flatten
   \param resolved list of already evaluated expression names, to avoid expanding circular references
  */
  void FlattenExpression(std::string &expression, const std::vector<std::string> &resolved);

  /*!
   \brief Resolve all variable conditions containing expressions to a single evaluatable condition.
  */
  void FlattenSkinVariableConditions();

  void SetDefaults(tinyxml2::XMLElement* node);
  void ResolveIncludes(tinyxml2::XMLElement* node,
                       std::map<INFO::InfoPtr, bool>* xmlIncludeConditions = nullptr);
  void ResolveConstants(tinyxml2::XMLElement* node);
  void ResolveExpressions(tinyxml2::XMLElement* node);

  typedef std::map<std::string, std::string> Params;
  static void InsertNested(tinyxml2::XMLElement* controls,
                           tinyxml2::XMLElement* include,
                           tinyxml2::XMLElement* node);
  static bool GetParameters(const tinyxml2::XMLElement* include,
                            const char* valueAttribute,
                            Params& params);
  static void ResolveParametersForNode(tinyxml2::XMLElement* node, const Params& params);
  static ResolveParamsResult ResolveParameters(const std::string& strInput, std::string& strOutput, const Params& params);

  std::string ResolveConstant(const std::string &constant) const;
  std::string ResolveExpressions(const std::string &expression) const;

  std::vector<std::string> m_files;

  struct StringHash
  {
    using is_transparent = void; // Enables heterogeneous operations.
    std::size_t operator()(std::string_view sv) const
    {
      std::hash<std::string_view> hasher;
      return hasher(sv);
    }
  };

  //! Owns the copies of the include, default and variable definitions the maps point to
  CXBMCTinyXML2 m_definitions;
  std::unordered_map<std::string,
                     std::pair<const tinyxml2::XMLElement*, Params>,
                     StringHash,
                     std::equal_to<>>
      m_includes;
  std::unordered_map<std::string, const tinyxml2::XMLElement*, StringHash, std::equal_to<>>
      m_defaults;
  std::unordered_map<std::string, tinyxml2::XMLElement*, StringHash, std::equal_to<>>
      m_skinvariables;
  std::unordered_map<std::string, std::string, StringHash, std::equal_to<>> m_constants;
  std::unordered_map<std::string, std::string, StringHash, std::equal_to<>> m_expressions;

  KODI::GUILIB::CSkinMapManager m_skinMapManager;
};
