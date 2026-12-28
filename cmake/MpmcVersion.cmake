# Sets MPMC_GIT_VERSION. The nearest vX.Y.Z git tag is the version; no file in the repo repeats it.
#   source tarball     git archive wrote the tag into archive-version.txt (.gitattributes)
#   git checkout       git describe
#   anything else      0.0.0
set(MPMC_GIT_VERSION 0.0.0)
set(tag_pattern "^v([0-9]+\\.[0-9]+\\.[0-9]+)")

file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/archive-version.txt" described LIMIT_COUNT 1)

# Only our own .git: a copy vendored into another repository must not report that repository's tag.
if(NOT described MATCHES "${tag_pattern}" AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/../.git")
  find_package(Git QUIET)
  if(Git_FOUND)
    # --git-dir beats an inherited GIT_DIR, which git sets for hooks.
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" "--git-dir=${CMAKE_CURRENT_LIST_DIR}/../.git" describe --tags
              --match "v[0-9]*"
      OUTPUT_VARIABLE described
      OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  endif()
endif()

if(described MATCHES "${tag_pattern}")
  set(MPMC_GIT_VERSION "${CMAKE_MATCH_1}")
else()
  message(STATUS "mpmc: no version tag found, building as ${MPMC_GIT_VERSION}")
endif()
