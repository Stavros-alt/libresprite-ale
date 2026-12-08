# cmake support for lua 5.4 by LibreSprite contributors (vendored, mirrors quickjs-amalgam)

file(GLOB LUA_CORE_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/l*.c)
list(REMOVE_ITEM LUA_CORE_SOURCES
  ${CMAKE_CURRENT_SOURCE_DIR}/src/lua.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/luac.c)

add_library(lua54 STATIC ${LUA_CORE_SOURCES})
set_target_properties(lua54 PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
target_include_directories(lua54 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(UNIX)
  target_compile_definitions(lua54 PUBLIC LUA_USE_DLOPEN)
  if(NOT ANDROID)
    target_compile_definitions(lua54 PUBLIC LUA_USE_POSIX)
  endif()
  target_link_libraries(lua54 PUBLIC m dl)
endif()
