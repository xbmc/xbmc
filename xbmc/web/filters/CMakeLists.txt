set(SOURCES ContentFilterLists.cpp
            ContentFilterViews.cpp
            ContentRuleMatcher.cpp
            ContentRules.cpp)

set(HEADERS ContentFilterLists.h
            ContentFilterViews.h
            ContentRuleMatcher.h
            ContentRules.h)

core_add_library(web_filters)
